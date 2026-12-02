import torch
import torch.nn as nn

class AdvancedISPGLoss(nn.Module):
    def __init__(self, alpha_sym=0.1, alpha_edge=0.05):
        super().__init__()
        self.alpha_sym = alpha_sym
        self.alpha_edge = alpha_edge
        
        # 💡 針對 RGGB 通道賦予權重：[R, G1, G2, B]
        # 因為綠色有兩個通道，且人眼敏感，適度拉高綠色權重可以讓綠色更飽和自然
        self.register_buffer('channel_weights', torch.tensor([1.0, 1.8, 1.8, 1.0]).view(1, 4, 1, 1))

    def forward(self, output, target):
        output = output.float()
        target = target.float()

        # 1. 加權 L1 Loss (強化綠色通道的還原度)
        channel_l1 = torch.abs(output - target) * self.channel_weights
        base_l1 = torch.mean(channel_l1)

        # 2. 綠色通道對稱約束 (徹底消滅 Demosaic 產生的網格色斑)
        g1_out = output[:, 1, :, :]
        g2_out = output[:, 2, :, :]
        g1_target = target[:, 1, :, :]
        g2_target = target[:, 2, :, :]
        sym_loss = torch.mean(torch.abs((g1_out - g2_out) - (g1_target - g2_target)))

        # 3. 邊緣梯度損失 (找回邊緣銳利度，消除糊感)
        edge_out_x = torch.abs(output[:, :, :, :-1] - output[:, :, :, 1:])
        edge_out_y = torch.abs(output[:, :, :-1, :] - output[:, :, 1:, :])
        edge_target_x = torch.abs(target[:, :, :, :-1] - target[:, :, :, 1:])
        edge_target_y = torch.abs(target[:, :, :-1, :] - target[:, :, 1:, :])
        edge_loss = torch.mean(torch.abs(edge_out_x - edge_target_x)) + \
                    torch.mean(torch.abs(edge_out_y - edge_target_y))

        # 4. 總合
        total_loss = base_l1 + (self.alpha_sym * sym_loss) + (self.alpha_edge * edge_loss)
        return total_loss