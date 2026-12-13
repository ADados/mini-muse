"""microWakeWord's streaming MixedNet in PyTorch, shaped exactly like the
firmware's model contract (esp32/components/muse_wakeword/ww_model.h):

  first conv 24 filters, kernel 5, stride 3; MixConv blocks with kernels
  [5], [7, 11], [9, 15], [23], 32 pointwise filters each; 17 final frames
  flattened into one sigmoid unit.

`MixedNet` is the training form: it reads a whole window of feature frames,
NCHW [B, 40, T, 1] with T = WINDOW_FRAMES, and returns one probability.
`StreamingMixedNet` holds the same weights and computes the same output one
30 ms step at a time: (p, h0'..h5') = forward(x, h0..h5), x being the newest
three frames and h the six int8-able ring buffers the firmware keeps.
"""

import torch
import torch.nn as nn
import torch.nn.functional as F

FEATURES = 40
STRIDE = 3
FIRST_FILTERS = 24
FIRST_KERNEL = 5
POINTWISE = [32, 32, 32, 32]
KERNELS = [[5], [7, 11], [9, 15], [23]]
FINAL_FRAMES = 17
# Feature frames a training window needs so the last layer sees FINAL_FRAMES.
_after_first = FINAL_FRAMES + sum(max(k) - 1 for k in KERNELS)
WINDOW_FRAMES = STRIDE * (_after_first - 1) + FIRST_KERNEL   # 203 (2.03 s)

STATE_CHANNELS = [FEATURES, FIRST_FILTERS] + POINTWISE      # 40 24 32 32 32 32
STATE_LENGTHS = [FIRST_KERNEL - STRIDE] + [max(k) - 1 for k in KERNELS] + [FINAL_FRAMES - 1]


def split_channels(total, groups):
    split = [total // groups] * groups
    split[0] += total - sum(split)
    return split


class Block(nn.Module):
    def __init__(self, cin, cout, kernels):
        super().__init__()
        self.kernels = kernels
        self.splits = split_channels(cin, len(kernels))
        self.dw = nn.ModuleList(
            nn.Conv2d(c, c, (k, 1), groups=c, bias=True) for c, k in zip(self.splits, kernels)
        )
        self.pw = nn.Conv2d(cin, cout, 1, bias=False)
        self.bn = nn.BatchNorm2d(cout, momentum=0.01, eps=1e-3)

    def mix(self, x):
        """Valid depthwise convs over the time axis (dim 2), aligned at the end."""
        if len(self.kernels) == 1:
            return self.dw[0](x)
        outs, start = [], 0
        kmax = max(self.kernels)
        for conv, c, k in zip(self.dw, self.splits, self.kernels):
            part = x[:, start:start + c]
            start += c
            # Keep only the frames the widest kernel's output covers.
            part = part[:, :, kmax - k:]
            outs.append(conv(part))
        return torch.cat(outs, dim=1)

    def forward(self, x):
        return F.relu(self.bn(self.pw(self.mix(x))))


class MixedNet(nn.Module):
    def __init__(self):
        super().__init__()
        self.conv = nn.Conv2d(FEATURES, FIRST_FILTERS, (FIRST_KERNEL, 1), stride=(STRIDE, 1), bias=False)
        cins = [FIRST_FILTERS] + POINTWISE[:-1]
        self.blocks = nn.ModuleList(Block(ci, co, k) for ci, co, k in zip(cins, POINTWISE, KERNELS))
        self.fc = nn.Linear(POINTWISE[-1] * FINAL_FRAMES, 1)

    def logits(self, x):
        """x: [B, 40, T, 1], T >= WINDOW_FRAMES; returns logits for every
        position the network can produce (last = newest), [B, n]."""
        h = F.relu(self.conv(x))
        for b in self.blocks:
            h = b(h)
        # h: [B, 32, L, 1]; slide the 17-frame head along L.
        h = h.squeeze(3)                                  # [B, 32, L]
        win = h.unfold(2, FINAL_FRAMES, 1)                # [B, 32, n, 17]
        win = win.permute(0, 2, 1, 3).flatten(2)          # [B, n, 32*17]  (c-major)
        return self.fc(win).squeeze(-1)

    def forward(self, x):
        return torch.sigmoid(self.logits(x)[:, -1])


class StreamingBlock(nn.Module):
    def __init__(self, block: Block):
        super().__init__()
        self.kernels = block.kernels
        self.splits = block.splits
        self.dw = block.dw
        self.pw = block.pw
        self.bn = block.bn

    def forward(self, buf):
        # buf: [1, C, max(k), 1] = state (max(k)-1 frames) + newest frame
        kmax = max(self.kernels)
        if len(self.kernels) == 1:
            m = self.dw[0](buf)
        else:
            outs, start = [], 0
            for conv, c, k in zip(self.dw, self.splits, self.kernels):
                outs.append(conv(buf[:, start:start + c, kmax - k:]))
                start += c
            m = torch.cat(outs, dim=1)
        return F.relu(self.bn(self.pw(m)))


class StreamingMixedNet(nn.Module):
    def __init__(self, net: MixedNet):
        super().__init__()
        self.conv = net.conv
        self.blocks = nn.ModuleList(StreamingBlock(b) for b in net.blocks)
        self.fc = net.fc

    def forward(self, x, h0, h1, h2, h3, h4, h5):
        c = torch.cat([h0, x], dim=2)                     # [1, 40, 5, 1]
        n0 = c[:, :, STRIDE:]
        a = F.relu(self.conv(c))                          # [1, 24, 1, 1]
        new = [n0]
        for blk, h in zip(self.blocks, (h1, h2, h3, h4)):
            c = torch.cat([h, a], dim=2)
            new.append(c[:, :, 1:])
            a = blk(c)
        c = torch.cat([h5, a], dim=2)                     # [1, 32, 17, 1]
        new.append(c[:, :, 1:])
        p = torch.sigmoid(self.fc(c.flatten(1)))          # [1, 1]
        return (p, *new)


def zero_states(batch=1, device="cpu"):
    return [torch.zeros(batch, c, l, 1, device=device) for c, l in zip(STATE_CHANNELS, STATE_LENGTHS)]


if __name__ == "__main__":
    print("window frames", WINDOW_FRAMES, "states", list(zip(STATE_CHANNELS, STATE_LENGTHS)))
    net = MixedNet().eval()
    for m in net.modules():
        if isinstance(m, nn.BatchNorm2d):
            m.running_mean.normal_(0, 0.1); m.running_var.uniform_(0.5, 1.5)
    print("params", sum(p.numel() for p in net.parameters()))
    T = WINDOW_FRAMES + 3 * 20
    x = torch.rand(1, FEATURES, T, 1) * 20
    with torch.no_grad():
        full = torch.sigmoid(net.logits(x))[0]
        s = StreamingMixedNet(net).eval()
        st = zero_states()
        outs = []
        xs = x[:, :, 2:]   # align the stride phase with the full form
        for i in range(0, xs.shape[2], 3):
            p, *st = s(xs[:, :, i:i + 3], *st)
            outs.append(p.item())
    # Streaming output at step j (frames up to 3j+2) == full position matching
    n = len(full)
    stream_tail = torch.tensor(outs[-n:])
    print("max diff", (stream_tail - full).abs().max().item(), n)
