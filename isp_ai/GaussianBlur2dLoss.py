import torch
import torch.nn as nn
import torch.nn.functional as F

class GaussianBlur2d(nn.Module):
    """可微分的 PyTorch 2D 高斯濾波器（動態適應通道數）"""
    def __init__(self, kernel_size=5, sigma=1.0):
        super().__init__()
        self.kernel_size = kernel_size
        self.sigma = sigma
        self.register_buffer('kernel', None, persistent=False)
        
    def _get_kernel(self, channels, device, dtype):
        if self.kernel is not None and self.kernel.shape[0] == channels and self.kernel.device == device:
            return self.kernel
            
        coords = torch.arange(self.kernel_size, dtype=dtype, device=device)
        coords -= self.kernel_size // 2
        g = torch.exp(-(coords ** 2) / (2 * self.sigma ** 2))
        g /= g.sum()
        
        g2d = g[:, None] * g[None, :]
        g2d = g2d / g2d.sum()
        
        kernel = g2d.expand(channels, 1, self.kernel_size, self.kernel_size)
        self.kernel = kernel
        return kernel

    def forward(self, x):
        c = x.shape[1]
        kernel = self._get_kernel(c, x.device, x.dtype)
        padding = self.kernel_size // 2
        return F.conv2d(x, kernel, padding=padding, groups=c)


class SobelEdgeLoss(nn.Module):
    """計算 X 軸與 Y 軸梯度的 Sobel 邊緣損失，專門保證邊緣銳利度"""
    def __init__(self):
        super().__init__()
        # 定義 Sobel 核心
        sobel_x = torch.tensor([[-1, 0, 1], 
                                [-2, 0, 2], 
                                [-1, 0, 1]], dtype=torch.float32)
        sobel_y = torch.tensor([[-1, -2, -1], 
                                [ 0,  0,  0], 
                                [ 1,  2,  1]], dtype=torch.float32)
        
        self.register_buffer('sobel_x', sobel_x.view(1, 1, 3, 3))
        self.register_buffer('sobel_y', sobel_y.view(1, 1, 3, 3))

    def forward(self, pred, target):
        c = pred.shape[1]
        weight_x = self.sobel_x.repeat(c, 1, 1, 1).to(pred.device)
        weight_y = self.sobel_y.repeat(c, 1, 1, 1).to(pred.device)

        # 計算預測圖的梯度
        pred_grad_x = F.conv2d(pred, weight_x, padding=1, groups=c)
        pred_grad_y = F.conv2d(pred, weight_y, padding=1, groups=c)

        # 計算真實圖的梯度
        target_grad_x = F.conv2d(target, weight_x, padding=1, groups=c)
        target_grad_y = F.conv2d(target, weight_y, padding=1, groups=c)  # <--- 這裡原本多了一個括號，已移除

        # 計算梯度之間的 L1 誤差
        loss_edge_x = F.l1_loss(pred_grad_x, target_grad_x)
        loss_edge_y = F.l1_loss(pred_grad_y, target_grad_y)

        return loss_edge_x + loss_edge_y


class ISPRobustLossWithEdge(nn.Module):
    def __init__(self, w_l1=1.0, w_blur=1.0, w_edge=1.2, w_cosine=0.8, kernel_size=5, sigma=1.2):
        super().__init__()
        self.w_l1 = w_l1
        self.w_blur = w_blur
        self.w_edge = w_edge
        self.w_cosine = w_cosine
        
        self.blur = GaussianBlur2d(kernel_size=kernel_size, sigma=sigma)
        self.edge_loss = SobelEdgeLoss()

    def forward(self, pred, target):
        # 1. 基礎 L1 Loss (顧全整體亮度)
        loss_l1 = F.l1_loss(pred, target)
        
        # 2. 低通模糊 Loss (顧全大色塊與色彩飽和度)
        pred_blur = self.blur(pred)
        target_blur = self.blur(target)
        loss_blur = F.l1_loss(pred_blur, target_blur)
        
        # 3. 邊緣/梯度 Loss (關鍵：鎖死邊緣銳利度，打敗傳統 ISP 模糊感)
        loss_edge = self.edge_loss(pred, target)
        
        # 4. Cosine Color Loss (顧全色相、矯正偏色)
        pred_flat = pred.view(pred.size(0), pred.size(1), -1)
        target_flat = target.view(target.size(0), target.size(1), -1)
        cosine_sim = F.cosine_similarity(pred_flat, target_flat, dim=1, eps=1e-8).mean()
        loss_cosine = 1.0 - cosine_sim
        
        # 總和 Loss
        total_loss = (self.w_l1 * loss_l1) + \
                     (self.w_blur * loss_blur) + \
                     (self.w_edge * loss_edge) + \
                     (self.w_cosine * loss_cosine)
                     
        return total_loss