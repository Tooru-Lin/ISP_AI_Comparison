import torch
import torch.nn as nn
import torch.nn.functional as F

class CharbonnierLoss(nn.Module):
    def __init__(self, eps=1e-3):
        super().__init__()
        self.eps = eps

    def forward(self, pred, target):
        diff = pred - target
        loss = torch.sqrt(diff * diff + self.eps * self.eps)
        return torch.mean(loss)
    
class WeightedCharbonnierLoss(nn.Module):
    """
    改進版：
    1. 通道權重維持 (R=1.0, G1=1.3, G2=1.3, B=1.2)，防止夕陽黃。
    2. 亮部過曝懲罰 (Highlight Penalty)：高光區超出一律重罰。
    3. 暗部過亮懲罰 (Dark Over-lift Penalty)：在 GT 本身很暗的區域，若預測比 GT 亮，重罰！
    """
    def __init__(self, eps=1e-3, overexp_weight=3.0, dark_lift_weight=3.0):
        super().__init__()
        self.eps = eps
        self.overexp_weight = overexp_weight
        self.dark_lift_weight = dark_lift_weight  # 新增：防止暗部被無腦拉亮
        
        self.register_buffer('weights', torch.tensor([1.0, 1.4, 1.4, 1.0], dtype=torch.float32))

    def forward(self, pred, target):
        diff = pred - target
        loss = torch.sqrt(diff * diff + self.eps * self.eps) # [B, 4, H, W]
        
        # 1. 套用通道權重
        weights = self.weights.view(1, 4, 1, 1).to(dtype=pred.dtype, device=pred.device)
        weighted_loss = loss * weights
        
        # 2. 亮部防過曝懲罰：GT 是高光 (>0.7) 且預測比 GT 亮
        highlight_mask = (target > 0.7) & (diff > 0)
        
        # 3. 暗部防過亮懲罰（核心修改）：GT 是極暗 (<0.1) 且預測比 GT 亮（代表暗部被浮起、產生霧感）
        dark_lift_mask = (target < 0.1) & (diff > 0)
        
        # 組合懲罰係數
        penalty = torch.ones_like(pred)
        penalty = torch.where(highlight_mask, self.overexp_weight, penalty)
        penalty = torch.where(dark_lift_mask, self.dark_lift_weight, penalty)
        
        return torch.mean(weighted_loss * penalty)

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

        w_dx = self.weight_dx.to(dtype=pred.dtype, device=pred.device)
        w_dy = self.weight_dy.to(dtype=pred.dtype, device=pred.device)
        
        # 必須針對 4 個通道分別計算，避免跨 Bayer 頻道計算梯度造成崩潰
        for i in range(c):
            p_channel = pred[:, i:i+1, :, :]
            t_channel = target[:, i:i+1, :, :]
            
            pred_dx = F.conv2d(p_channel, w_dx, padding=1)
            pred_dy = F.conv2d(p_channel, w_dy, padding=1)
            target_dx = F.conv2d(t_channel, w_dx, padding=1)
            target_dy = F.conv2d(t_channel, w_dy, padding=1)

            loss_dx = torch.mean(torch.abs(pred_dx - target_dx))
            loss_dy = torch.mean(torch.abs(pred_dy - target_dy))
            total_loss += (loss_dx + loss_dy)
            
        return total_loss / c

class RelativePreDemosaicColorLoss(nn.Module):
    """
    改進版色彩矩陣 Loss：
    使用「相對誤差 (Relative Error)」除以目標亮度，
    讓極暗部的色彩偏移（如夕陽黃）與亮部擁有同等的梯度權重！
    """
    def __init__(self, eps=1e-2):
        super().__init__()
        self.eps = eps # 防止暗部除以 0 爆炸，設為 1e-2 較穩健
        
        projection_matrix = torch.tensor([
            [1.0, 0.0, 0.0, 0.0],  # R_out = R
            [0.0, 0.5, 0.5, 0.0],  # G_out = (G1 + G2) / 2
            [0.0, 0.0, 0.0, 1.0]   # B_out = B
        ], dtype=torch.float32)
        
        self.register_buffer('proj_matrix', projection_matrix)

    def forward(self, pred_raw, target_raw):
        weight = self.proj_matrix.view(3, 4, 1, 1).to(dtype=pred_raw.dtype, device=pred_raw.device)

        pred_rgb = F.conv2d(pred_raw, weight)
        target_rgb = F.conv2d(target_raw, weight)

        # 計算相對色彩誤差：|Pred - Target| / (Target + eps)
        # 這能強迫模型在暗部也死守 R:G:B 比例，不讓藍色流失
        diff = torch.abs(pred_rgb - target_rgb)
        rel_loss = diff / (torch.abs(target_rgb) + self.eps)
        
        return torch.mean(rel_loss)

    
class RawBayerHybridLoss(nn.Module):
    def __init__(self, charb_weight=1.0, gdl_weight=0.1, demosiac_weight=0.2):
        super().__init__()
        self.charb_weight = charb_weight
        self.gdl_weight = gdl_weight
        self.demosiac_weight = demosiac_weight  # 稍微調高色彩矩陣權重，鎖死綠色
        
        self.charbonnier = WeightedCharbonnierLoss()
        self.gdl = GradientDifferenceLoss()
        self.demosiac_loss_fn = RelativePreDemosaicColorLoss()

    def forward(self, pred, target):
        loss_charb = self.charbonnier(pred, target)
        loss_gdl = self.gdl(pred, target)
        loss_demosiac = self.demosiac_loss_fn(pred, target)
        
        total_loss = (self.charb_weight * loss_charb) + \
                     (self.gdl_weight * loss_gdl) + \
                     (self.demosiac_weight * loss_demosiac)

        return total_loss, {
            "loss_charb": loss_charb.item(),
            "loss_gdl": loss_gdl.item(),
            "loss_demosiac": loss_demosiac.item()
        }