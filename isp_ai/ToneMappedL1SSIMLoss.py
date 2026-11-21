import torch
import torch.nn as nn
import torch.nn.functional as F
from torchmetrics.image import StructuralSimilarityIndexMeasure

class ToneMappedL1SSIMLoss(nn.Module):
    def __init__(self, device, alpha=0.84, eps=1e-4):
        super().__init__()
        self.alpha = alpha
        self.eps = eps
        self.l1_loss = nn.L1Loss()
        # SSIM 初始化並搬移至指定 device
        self.ssim = StructuralSimilarityIndexMeasure(data_range=1.0).to(device)

    def forward(self, output, target):
        output = output.float()
        target = target.float()

        # 💡 關鍵防護：確保送進 log 的數值絕對大於 0，防止 NaN 炸彈
        # 這樣既允許輸出大於 1，又徹底封殺了負數帶來的 log(負數) 崩潰
        output_safe = torch.clamp(output, min=self.eps)
        target_safe = torch.clamp(target, min=self.eps)

        # 1. 修正：直接取 log，不再重複加 eps
        output_log = torch.log(output_safe)
        target_log = torch.log(target_safe)
        loss_l1 = self.l1_loss(output_log, target_log)

        # 2. Gamma 空間計算 SSIM (0.454 接近 1/2.2)
        output_gamma = torch.pow(output_safe, 0.454)
        target_gamma = torch.pow(target_safe, 0.454)
        ssim_val = self.ssim(output_gamma, target_gamma)

        # 3. 結合 Loss
        return self.alpha * (1.0 - ssim_val) + (1.0 - self.alpha) * loss_l1