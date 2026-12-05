import torch
import torch.nn as nn
import torch.nn.functional as F

class UNet(nn.Module):
    def __init__(self, in_channels=4, out_channels=4):
        super().__init__()

        # 將 BatchNorm 改為 InstanceNorm，更適合圖像重建/ISP 任務
        def CIR(in_ch, out_ch):
            return nn.Sequential(
                nn.Conv2d(in_ch, out_ch, 3, padding=1),
                nn.InstanceNorm2d(out_ch, affine=True),
                nn.LeakyReLU(0.2, inplace=True)
            )

        self.enc1 = CIR(in_channels, 32)
        self.enc2 = CIR(32, 64)
        self.enc3 = CIR(64, 128)
        self.enc4 = CIR(128, 256)
        self.bottom = CIR(256, 512)

        self.dec1 = CIR(512 + 256, 256)
        self.dec2 = CIR(256 + 128, 128)
        self.dec3 = CIR(128 + 64, 64)
        self.dec4 = CIR(64 + 32, 32)

        self.outc = nn.Conv2d(32, out_channels, 1)
        
        

    def forward(self, x):
        e1 = self.enc1(x)
        e2 = self.enc2(F.max_pool2d(e1, 2))
        e3 = self.enc3(F.max_pool2d(e2, 2))
        e4 = self.enc4(F.max_pool2d(e3, 2))
        b = self.bottom(F.max_pool2d(e4, 2))

        # 改用 F.interpolate (Bilinear) 放大，徹底消滅條紋與網格偽影
        d1_up = F.interpolate(b, scale_factor=2, mode='bilinear', align_corners=False)
        d1 = self.dec1(torch.cat([d1_up, e4], dim=1))

        d2_up = F.interpolate(d1, scale_factor=2, mode='bilinear', align_corners=False)
        d2 = self.dec2(torch.cat([d2_up, e3], dim=1))

        d3_up = F.interpolate(d2, scale_factor=2, mode='bilinear', align_corners=False)
        d3 = self.dec3(torch.cat([d3_up, e2], dim=1))

        d4_up = F.interpolate(d3, scale_factor=2, mode='bilinear', align_corners=False)
        d4 = self.dec4(torch.cat([d4_up, e1], dim=1))
        out = self.outc(d4)
        
        return torch.sigmoid(out)
