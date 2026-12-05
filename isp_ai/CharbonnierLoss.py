import torch
import torch.nn as nn
import torch.nn.functional as F

class CharbonnierLoss(nn.Module):
    """平滑版 L1 損失函數，對低光雜訊具備極佳的穩定性"""
    def __init__(self, eps=1e-3):
        super().__init__()
        self.eps = eps

    def forward(self, pred, target):
        diff = pred - target
        loss = torch.sqrt(diff * diff + self.eps * self.eps)
        return torch.mean(loss)

class GradientDifferenceLoss(nn.Module):
    """梯度差異損失 (GDL)，強迫預測圖的邊緣趨勢與 GT 一致，用於壓制條紋與模糊"""
    def __init__(self):
        super().__init__()
        # Sobel 算子：水平與垂直方向梯度
        self.register_buffer('weight_dx', torch.tensor([[[[-1, 0, 1], [-2, 0, 2], [-1, 0, 1]]]], dtype=torch.float32))
        self.register_buffer('weight_dy', torch.tensor([[[[-1, -2, -1], [0, 0, 0], [1, 2, 1]]]], dtype=torch.float32))

    def forward(self, pred, target):
        b, c, h, w = pred.shape
        total_loss = 0.0
        
        # 必須針對 4 個通道分別計算，避免跨 Bayer 頻道計算梯度造成崩潰
        for i in range(c):
            p_channel = pred[:, i:i+1, :, :]
            t_channel = target[:, i:i+1, :, :]
            
            # 複製 kernel 以匹配當前 channel 的 device 與 dtype
            w_dx = self.weight_dx.to(pred.device)
            w_dy = self.weight_dy.to(pred.device)

            pred_dx = F.conv2d(p_channel, w_dx, padding=1)
            pred_dy = F.conv2d(p_channel, w_dy, padding=1)
            target_dx = F.conv2d(t_channel, w_dx, padding=1)
            target_dy = F.conv2d(t_channel, w_dy, padding=1)

            loss_dx = torch.mean(torch.abs(pred_dx - target_dx))
            loss_dy = torch.mean(torch.abs(pred_dy - target_dy))
            total_loss += (loss_dx + loss_dy)
            
        return total_loss / c

class RawBayerHybridLoss(nn.Module):
    """
    針對 4 通道 Bayer RAW 的複合 Loss：
    Charbonnier (像素精度) + GDL (邊緣與條紋壓制)
    """
    def __init__(self, charb_weight=1.0, gdl_weight=0.1):
        super().__init__()
        self.charb_weight = charb_weight
        self.gdl_weight = gdl_weight
        
        self.charbonnier = CharbonnierLoss()
        self.gdl = GradientDifferenceLoss()

    def forward(self, pred, target):
        # 1. 像素級精度損失
        loss_charb = self.charbonnier(pred, target)
        
        # 2. 邊緣與條紋抑制損失（分通道計算）
        loss_gdl = self.gdl(pred, target)
        
        # 3. 組合加權
        total_loss = (self.charb_weight * loss_charb) + (self.gdl_weight * loss_gdl)
        
        return total_loss, {
            "loss_charb": loss_charb.item(),
            "loss_gdl": loss_gdl.item()
        }