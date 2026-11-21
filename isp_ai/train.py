import torch
import torch.nn as nn
import torch.optim as optim
from tqdm import tqdm
import os
import sys
import time
import numpy as np
import pytorch_ssim
import onnx
import onnxoptimizer
from onnxruntime.quantization import quantize_dynamic, QuantType
from torch.utils.data import DataLoader
from torchvision import transforms
from torch.utils.tensorboard import SummaryWriter
from torchmetrics.image import StructuralSimilarityIndexMeasure
from PIL import Image


sys.path.append(os.path.abspath(os.path.join(os.path.dirname(__file__), '..')))
from isp_ai.unet import UNet
from common.PreprocessedCropDataset import PreprocessedCropDataset
from common.common_func import *
from common.BayerDataset import BayerDataset
import cv2
from onnx import numpy_helper
import gc
from onnxconverter_common import float16
import re


device = torch.device("cuda" if torch.cuda.is_available() else "cpu")
ssim = StructuralSimilarityIndexMeasure(data_range=1.0).to(device)


def l1_ssim_loss(output, target, alpha=0.5, beta=0.0):
    output = output.float()
    target = target.float()

    # 1. SSIM Loss
    ssim_loss = 1.0 - ssim(output, target)

    # 2. 亮度加權 L1 Loss (使用人眼感光權重 ITU-R 601/709)
    weights = torch.tensor([0.299, 0.587, 0.114], device=target.device).view(1, 3, 1, 1)
    luma_target = torch.sum(target * weights, dim=1, keepdim=True)
    dark_weight = 1.0 + (1.0 - torch.clamp(luma_target, 0, 1))
    l1_val = torch.mean(dark_weight * torch.abs(output - target))

    # 3. 標準色彩夾角 Loss (當 beta > 0 時才計算，省下 GPU 算力)
    if beta > 0:
        dot = torch.sum(output * target, dim=1, keepdim=True)
        norm_out = torch.norm(output, dim=1, keepdim=True) + 1e-6
        norm_target = torch.norm(target, dim=1, keepdim=True) + 1e-6
        color_loss = torch.mean(1.0 - (dot / (norm_out * norm_target)))
    else:
        color_loss = 0.0

    return alpha * ssim_loss + (0.9 - alpha) * l1_val + beta * color_loss



# --- 輔助函式：從檔名解析快門時間計算 Ratio ---
def extract_exposure_time(path):
    match = re.search(r"_([\d\.]+)s\.", path)
    if match:
        return float(match.group(1))
    return 1.0

def main():
    train_dataset   = PreprocessedCropDataset("./data/raw/Sony/Sony_train_list.txt", "./data/raw/Sony/Train_Crops", mmap_mode="r")
    val_dataset = PreprocessedCropDataset("./data/raw/Sony/Sony_val_list.txt", "./data/raw/Sony/Val_Crops", mmap_mode="r")

    train_loader = DataLoader(train_dataset, batch_size=6, shuffle=True, num_workers=6, pin_memory=False, persistent_workers=True)
    val_loader = DataLoader(val_dataset, batch_size=6, shuffle=False, num_workers=6, pin_memory=False, persistent_workers=True)

    # 使用 GPU (如果可用)
    print(f"Using device: {device}")

    # 建立模型、損失函數和優化器
    model = UNet().to(device)

    # 💡 建議將 lr 從 1e-5 改為 1e-4
    optimizer = optim.AdamW(model.parameters(), lr=2e-4, weight_decay=1e-5)

    # 💡 加入 Cosine Annealing Scheduler
    num_epochs = 500
    scheduler = optim.lr_scheduler.ReduceLROnPlateau(
        optimizer,
        mode="min",
        factor=0.5,  # 驗證損失卡住時，lr 乘以 0.5
        patience=8,  # 容忍 5 個 epoch 沒改善就降學習率
        min_lr=1e-6,
    )

    # 初始化 AMP Scaler
    scaler = torch.cuda.amp.GradScaler()

    # criterion = nn.SmoothL1Loss()
    criterion = l1_ssim_loss
    # criterion = ToneMappedL1SSIMLoss(device=device, alpha=0.84)

    # 建立 checkpoints 目錄
    os.makedirs("checkpoints", exist_ok=True)
    writer = SummaryWriter("runs/ISP_Demosaic")
    best_loss = float('inf')
    print_interval = 10  # 每隔多少秒打印一次

    # 從斷點繼續訓練
    # ckpt = torch.load("checkpoints/unet_ToneMapped_best125.pth")
    # model.load_state_dict(ckpt['model_state_dict'])
    # optimizer.load_state_dict(ckpt['optimizer_state_dict'])
    # start_epoch = ckpt['epoch'] + 1
    
    start_epoch = 0

    for epoch in range(start_epoch, num_epochs):

        model.train()
        total_loss = 0

        # -------------------------------------------------------------
        # 1. 訓練階段 (Train)
        # -------------------------------------------------------------
        gc.disable() # 💡 進入訓練迴圈前停用自動 GC，避免每個 Batch 交接時卡頓

        last_print = time.time()
        for batch_idx, (short_b, long_b, ratio_b) in enumerate(train_loader):

            #此時的 shape:
            # short_b: [Batch_Size, Num_Crops, C, H, W]
            # long_b:  [Batch_Size, Num_Crops, C, H, W]
            # ratio_b: [Batch_Size]

            B, N, C, H, W = short_b.shape

            short_b = short_b.view(B*N, C, H, W)  # Bayer 4ch
            long_b = long_b.view(B*N, 3, H*2, W*2) # RGB 3ch


            # 2. 將 ratio 擴展（Expand）對應到每一個 Crop
            # 因為同一個檔案切出來的 N 個 crop 都要乘上相同的 ratio
            # ratio_b shape: [B] -> 擴展後變成 [B, N] -> reshape 成 [B * N, 1, 1, 1] 方便廣播相乘
            ratio_b = ratio_b.to(device)
            ratio_b = ratio_b.unsqueeze(1).expand(B, N).reshape(-1, 1, 1, 1)

            # 3. 將資料移至 GPU
            short_b = short_b.to(device)
            long_b = long_b.to(device)


            # 4. 僅保留下限防護，不設上限截斷，讓物理高光完整保留
            short_scaled = short_b * ratio_b
            short_scaled = torch.clamp(short_scaled, min=1e-6)

            # 5. 透過開根號（類似 1/1.8 Gamma 壓縮），將大動態範圍平滑壓回 0~1 供 U-Net/Sigmoid 使用
            # 這樣既不會像 clamp 那樣死白切斷，又能讓輸入與輸出的尺度完美對齊！
            short_b_scaled = torch.pow(short_scaled, 1.0 / 1.8)

            optimizer.zero_grad()

            with torch.cuda.amp.autocast(): # 開啟 FP16 加速
                out = model(short_b_scaled)
                loss = criterion(out, long_b)
            
            scaler.scale(loss).backward()   # 💡 scaler 放大梯度並反向傳播
            scaler.step(optimizer)          # 💡 scaler 檢查梯度沒問題後更新權重
            scaler.update()                 # 💡 scaler 動態調整下一階段的放大倍率

            total_loss += loss.item()

            # -------------------------------
            # 每 print_interval 秒打印一次
            # -------------------------------
            if time.time() - last_print > print_interval:
                avg_loss = total_loss / (batch_idx + 1)
                progress = (batch_idx + 1) / len(train_loader) * 100
                sys.stdout.write(f"\rBatch {batch_idx+1}/{len(train_loader)} ({progress:.1f}%), Avg Loss: {avg_loss:.6f}")
                sys.stdout.flush()
                last_print = time.time()

        # 💡 Epoch 結束後手動清理一次並重新開啟
        gc.collect()
        gc.enable()

        avg_train_loss = total_loss / len(train_loader)
        print(f"\nEpoch [{epoch+1}/{num_epochs}], Train Loss: {avg_train_loss:.4f}")
        writer.add_scalar("Loss/train", avg_train_loss, epoch)



        # -------------------------------------------------------------
        # 2. 驗證階段 (Validation)
        # -------------------------------------------------------------
        gc.disable()  # 💡 進入 Val 迴圈「前」再次關閉

        model.eval()
        val_loss = 0
        with torch.no_grad():
            for short_b_val, long_b_val, ratio_b_val in val_loader:

                #此時的 shape:
                # short_b_val: [Batch_Size, Num_Crops, C, H, W]
                # long_b_val:  [Batch_Size, Num_Crops, C, H, W]
                # ratio_b_val: [Batch_Size]
                B, N, C, H, W = short_b_val.shape

                
                # 💡 1. 加入 non_blocking=True 加速異步搬移
                short_b_val = short_b_val.view(B * N, C, H, W)
                long_b_val = long_b_val.view(B * N, 3, H*2, W*2)

                # 2. 將 ratio 擴展（Expand）對應到每一個 Crop
                # 因為同一個檔案切出來的 N 個 crop 都要乘上相同的 ratio
                # ratio_b shape: [B] -> 擴展後變成 [B, N] -> reshape 成 [B * N, 1, 1, 1] 方便廣播相乘
                ratio_b_val = ratio_b_val.to(device)
                ratio_b_val = ratio_b_val.unsqueeze(1).expand(B, N).reshape(-1, 1, 1, 1)

                # 3. 將資料移至 GPU
                short_b_val = short_b_val.to(device)
                long_b_val = long_b_val.to(device)

                # 4. 關鍵：用 Ratio 對齊 short 數值量級（物理強弱校正）
                short_scaled_val = short_b_val * ratio_b_val
                short_scaled_val = torch.clamp(short_scaled_val, min=1e-6)
    
                # 5. 透過開根號（類似 1/1.8 Gamma 壓縮），將大動態範圍平滑壓回 0~1 供 U-Net/Sigmoid 使用
                # 這樣既不會像 clamp 那樣死白切斷，又能讓輸入與輸出的尺度完美對齊！
                short_b_scaled_val = torch.pow(short_scaled_val, 1.0 / 1.8)
                
                # 💡 2. 推論階段搭配 AMP/autocast 能減半 Val 階段的 VRAM 佔用
                with torch.cuda.amp.autocast():
                    out_val = model(short_b_scaled_val)
                    loss = criterion(out_val, long_b_val)

                # 💡 3. 確保使用 .item() 提取純純數值，避免殘留計算圖
                val_loss += loss.item()

        avg_val_loss = val_loss / len(val_loader)
        # print(f"[Val]   Epoch [{epoch+1}/{num_epochs}], Loss: {avg_val_loss:.4f}")
        writer.add_scalar("Loss/val", avg_val_loss, epoch + 1)

        # 💡 Val 迴圈結束後，手動清理並恢復 GC
        gc.collect()
        gc.enable()

        # 💡 更新學習率
        scheduler.step(avg_val_loss)

        current_lr = optimizer.param_groups[0]["lr"]
        print(
            f"[Val]   Epoch [{epoch+1}/{num_epochs}], Loss: {avg_val_loss:.4f} | Current"
            f" LR: {current_lr:.6e}"
        )
        
        # 保存模型
        if avg_val_loss < best_loss:
            best_loss = avg_val_loss
            torch.save({
                'epoch': epoch,
                'model_state_dict': model.state_dict(),
                'optimizer_state_dict': optimizer.state_dict()
            }, f"checkpoints/unet_ToneMapped_best{epoch+1}.pth")
            print(f"Model saved. (unet_ToneMapped_best{epoch+1}.pth)")





if __name__ == "__main__":

    # 訓練
    # ---------------------------------------------------------------------------------
    # main()




    # 優化
    # ---------------------------------------------------------------------------------

    # --- 1. 設定路徑 ---
    ckpt_path = "checkpoints/unet_ToneMapped_best68.pth"
    save_dir = "data/inference_output"
    os.makedirs(save_dir, exist_ok=True)

    # --- 2. 建立模型 ---
    device = torch.device("cuda" if torch.cuda.is_available() else "cpu")
    model = UNet().to(device)

    # --- 3. 載入訓練權重 ---
    ckpt = torch.load(ckpt_path, map_location=device)
    model.load_state_dict(ckpt["model_state_dict"])
    model.eval()

    # --- 4. 讀取並預處理輸入圖 ---
    txt_path = "./data/raw/Sony/Sony_train_list.txt"
    with open(txt_path, "r", encoding="utf-8") as f:
        lines = f.readlines()

    for i, line in enumerate(tqdm(lines)):
        parts = line.strip().split()
        if len(parts) < 2:
            continue

        short_rel_path = parts[0]
        long_rel_path = parts[1]

        short_path = os.path.join("./data/raw/Sony", short_rel_path)
        long_path = os.path.join("./data/raw/Sony", long_rel_path)
        short_unique_name = os.path.splitext(os.path.basename(short_path))[0]

        # --- 計算該張圖的 ratio ---
        t_short = extract_exposure_time(short_path)
        t_long = extract_exposure_time(long_path)
        ratio = t_long / t_short if t_short > 0 else 1.0

        # 讀取 Raw 並套用動態 AWB
        short_img, _ = BayerDataset.process_raw(short_path)



        # 轉為 Tensor [1, 4, H, W]
        short_img_np = np.transpose(short_img * ratio, (2, 0, 1))
        img = torch.from_numpy(short_img_np).unsqueeze(0).float().to(device)
        img = torch.clamp(img, min=1e-6)

        # 5. 透過開根號（類似 1/1.8 Gamma 壓縮），將大動態範圍平滑壓回 0~1 供 U-Net/Sigmoid 使用
        # 這樣既不會像 clamp 那樣死白切斷，又能讓輸入與輸出的尺度完美對齊！
        img = torch.pow(img, 1.0 / 1.8)

        # --- 5. 推論 ---
        with torch.no_grad():
            output = model(img)  # 預期輸出 [1, 3, H, W]

        print("Model raw output min:", output.min().item(), "max:", output.max().item())


        # # -----------------------Test Output-----------------------------
        # # 1. 搬到 CPU、拿掉 Batch 維度，並轉成 NumPy 陣列
        output_tensor_cpu = output.squeeze(0).detach().cpu()
        output_np_rgb = output_tensor_cpu.numpy()  # 此時形狀為 (3, H, W)

        # 2. 轉換維度從 (3, H, W) 變成 (H, W, 3)，符合 OpenCV 與 plt.imshow 的要求
        output_np_rgb = np.transpose(output_np_rgb, (1, 2, 0))

        # 3. 如果你想用剛剛寫好的 show_image 看結果
        output_np_bgr = cv2.cvtColor(output_np_rgb, cv2.COLOR_RGB2BGR)
        # show_image(output_np_rgb)

        cv2.imshow("Output Image", (output_np_bgr * 255).astype(np.uint8))
        cv2.waitKey(0)
        # # -----------------------Test Output-----------------------------



        # --- 6. 後處理與防呆提亮 ---
        # 💡 關鍵修正：將模型輸出的 BGR 轉回標準的 RGB 格式
        output = output.clamp(0, 1)

        # 準備儲存
        output_tensor_cpu = output.squeeze(0).cpu()
        output_tensor_cpu = output_tensor_cpu[[2, 1, 0], :, :]

        output_pil = transforms.ToPILImage()(output_tensor_cpu)

        save_path = os.path.join(save_dir, f"{short_unique_name}_pred.png")
        output_pil.save(save_path)

        # --- 7. ONNX 匯出與優化（僅在第一張圖執行一次） ---
        if i == 0:
            model_fp32 = "model_raw.onnx"
            model_fp32_opt = "model_optimized.onnx"
            model_int8 = "model_int8.onnx"

            torch.onnx.export(
                model,
                img,
                model_fp32,
                input_names=["input"],
                output_names=["output"],
                opset_version=17,
                dynamic_axes={
                    "input": {0: "batch_size", 2: "height", 3: "width"},
                    "output": {0: "batch_size", 2: "height", 3: "width"},
                },
                external_data=False,
                dynamo=False,
            )

            # 優化 ONNX 模型
            onnx_model_obj = onnx.load(model_fp32)
            passes = onnxoptimizer.get_fuse_and_elimination_passes()
            optimized_model = onnxoptimizer.optimize(onnx_model_obj, passes)
            onnx.save(optimized_model, model_fp32_opt)

            # 轉 FP16
            model_fp16 = float16.convert_float_to_float16(
                optimized_model, keep_io_types=True
            )
            onnx.save(model_fp16, "model_fp16.onnx")
            print("✅ FP16 模型轉換成功！")

            # 動態量化 INT8
            quantize_dynamic(
                model_input=model_fp32_opt,
                model_output=model_int8,
                weight_type=QuantType.QInt8,
            )
            print("✅ Quantization done. Saved to:", model_int8)

        # 測試前幾張就好
        if i >= 5:
            break

        print(f"🎉 測試與匯出流程全數完成！結果已儲存至: {save_dir}")