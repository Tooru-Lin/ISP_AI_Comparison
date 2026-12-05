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
import onnxruntime as ort
from onnxruntime.quantization import quantize_static, QuantType, CalibrationMethod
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
from GammaSpaceISPGLoss import AdvancedISPGLoss
from GaussianBlur2dLoss import ISPRobustLossWithEdge
from ISPDataReader import ISPDataReader
from CharbonnierLoss import RawBayerHybridLoss

device = torch.device("cuda" if torch.cuda.is_available() else "cpu")
ssim = StructuralSimilarityIndexMeasure(data_range=1.0).to(device)
gamma_space_ispg_loss = AdvancedISPGLoss(alpha_edge=0.03, alpha_sym=0.05).to(device)

def l1_ssim_loss(output, target, alpha=0.5):
    output = output.float()
    target = target.float()

    # 1. SSIM Loss (對 4 頻道進行批次計算)
    ssim_val = ssim(output, target)
    ssim_loss = 1.0 - torch.clamp(ssim_val, 0.0, 1.0)

    # 2. 亮度加權 L1 Loss (針對 4 通道 RGGB 調整權重)
    # 4 通道分別對應 R, G1, G2, B，此處給予均等的 0.25 權重計算區域亮度，或者可依需求微調
    weights = torch.tensor([0.25, 0.25, 0.25, 0.25], device=target.device).view(1, 4, 1, 1)
    luma_target = torch.sum(target * weights, dim=1, keepdim=True)
    
    # 針對暗部加權（讓網路更關注暗部噪點的消除）
    dark_weight = 1.0 + (1.0 - torch.clamp(luma_target, 0, 1))
    l1_val = torch.mean(dark_weight * torch.abs(output - target))

    # 3. 權重加總 (alpha 給 SSIM，1-alpha 給 L1)
    total_loss = alpha * ssim_loss + (1.0 - alpha) * l1_val

    return total_loss

def log_l1_loss(output, target, eps=1e-4):
    output = output.float()
    target = target.float()

    # 1. 加上極小的 eps 防止取 log 時變成負無窮大 (NaN)
    output_safe = torch.clamp(output, min=eps)
    target_safe = torch.clamp(target, min=eps)

    # 2. 轉換到 Log 空間計算 L1 Loss
    # 這樣可以自然地對暗部進行非線性加權，防止暗部被壓黑
    output_log = torch.log(output_safe)
    target_log = torch.log(target_safe)

    loss = torch.mean(torch.abs(output_log - target_log))
    return loss

# --- 輔助函式：從檔名解析快門時間計算 Ratio ---
def extract_exposure_time(path):
    match = re.search(r"_([\d\.]+)s\.", path)
    if match:
        return float(match.group(1))
    return 1.0

def main():
    train_dataset   = PreprocessedCropDataset("./data/raw/Sony/Sony_train_list.txt", "./data/raw/Sony/Train_Crops", mmap_mode="r")
    val_dataset = PreprocessedCropDataset("./data/raw/Sony/Sony_val_list.txt", "./data/raw/Sony/Val_Crops", mmap_mode="r")

    train_loader = DataLoader(train_dataset, batch_size=8, shuffle=True, num_workers=6, pin_memory=False, persistent_workers=True)
    val_loader = DataLoader(val_dataset, batch_size=8, shuffle=False, num_workers=6, pin_memory=False, persistent_workers=True)

    # 使用 GPU (如果可用)
    print(f"Using device: {device}")

    # 建立模型、損失函數和優化器
    model = UNet().to(device)

    # 💡 建議將 lr 從 1e-5 改為 1e-4
    optimizer = optim.AdamW(model.parameters(), lr=2e-4, weight_decay=1e-4)

    # 💡 加入 Cosine Annealing Scheduler
    num_epochs = 500
    scheduler = optim.lr_scheduler.ReduceLROnPlateau(
        optimizer,
        mode="min",
        factor=0.5,  # 驗證損失卡住時，lr 乘以 0.5
        patience=8,  # 容忍 15 個 epoch 沒改善就降學習率
        min_lr=1e-6,
    )

    # 初始化 AMP Scaler
    scaler = torch.cuda.amp.GradScaler()
    criterion = RawBayerHybridLoss().to(device)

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
            long_b = long_b.view(B*N, C, H, W) # Bayer 4ch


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
            short_scaled = torch.clamp(short_scaled, min=1e-5)
            long_b = torch.clamp(long_b, min=1e-5)
            

            # 5. 透過開根號（類似 1/1.8 Gamma 壓縮），將大動態範圍平滑壓回 0~1 供 U-Net/Sigmoid 使用
            # 這樣既不會像 clamp 那樣死白切斷，又能讓輸入與輸出的尺度完美對齊！
            short_scaled_gamma = torch.pow(short_scaled, 1.0 / 2.2)
            long_b_gamma = torch.pow(long_b, 1.0 / 2.2)

            optimizer.zero_grad()

            with torch.cuda.amp.autocast(): # 開啟 FP16 加速
                out = model(short_scaled_gamma)
                loss, loss_dict = criterion(out, long_b_gamma)
            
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
        writer.add_scalar("Loss/train", avg_train_loss, epoch + 1)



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
                long_b_val = long_b_val.view(B * N, C, H, W)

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
                short_scaled_val = torch.clamp(short_scaled_val, min=1e-5)
                long_b_val = torch.clamp(long_b_val, min=1e-5)
                
    
                # 5. 透過開根號（類似 1/1.8 Gamma 壓縮），將大動態範圍平滑壓回 0~1 供 U-Net/Sigmoid 使用
                # 這樣既不會像 clamp 那樣死白切斷，又能讓輸入與輸出的尺度完美對齊！
                short_scaled_val_gamma = torch.pow(short_scaled_val, 1.0 / 2.2)
                long_b_val_gamma = torch.pow(long_b_val, 1.0 / 2.2)



                # 💡 2. 推論階段搭配 AMP/autocast 能減半 Val 階段的 VRAM 佔用
                with torch.cuda.amp.autocast():
                    out_val = model(short_scaled_val_gamma)
                    loss, loss_dict = criterion(out_val, long_b_val_gamma)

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
                'optimizer_state_dict': optimizer.state_dict(),
                'best_loss': best_loss
            }, f"checkpoints/unet_ToneMapped_best.pth")
            print(f"Model saved. (unet_ToneMapped_best.pth)")





if __name__ == "__main__":

    # 訓練
    # ---------------------------------------------------------------------------------
    # main()




    # 優化
    # ---------------------------------------------------------------------------------

    # --- 1. 設定路徑 ---
    ckpt_path = "checkpoints/unet_ToneMapped_best.pth"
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
        raw_short, cam_mul_short, ccm_short = BayerDataset.readRaw(short_path)
        raw4ch_short = BayerDataset.preProcess(raw_short, black=512, white=16383, cam_mul=cam_mul_short)


        # 轉為 Tensor [1, 4, H, W]
        short_img_np = np.transpose(raw4ch_short * ratio, (2, 0, 1))
        short_img = torch.from_numpy(short_img_np).unsqueeze(0).float().to(device)
        short_img = torch.clamp(short_img, min=1e-6)

        # 5. 透過開根號（類似 1/1.8 Gamma 壓縮），將大動態範圍平滑壓回 0~1 供 U-Net/Sigmoid 使用
        # 這樣既不會像 clamp 那樣死白切斷，又能讓輸入與輸出的尺度完美對齊！
        short_gamma = torch.pow(short_img, 1.0 / 1.8)

        # --- 5. 推論 ---
        with torch.no_grad():
            output = model(short_gamma)  # 預期輸出 [1, 4, H, W]

        print("Model raw output min:", output.min().item(), "max:", output.max().item())



        # 1. 💡 必須先將 Tensor 從 GPU 搬回 CPU，並轉成 NumPy 陣列
        # 假設 output 形狀是 [1, 4, H, W]，先拿掉 batch 維度 -> [4, H, W]，再轉置成 [H, W, 4]
        output_np = output.squeeze(0).detach().cpu().numpy()  # shape: (4, H, W)
        output_np = np.transpose(output_np, (1, 2, 0)) # 調整為 (H, W, 4)
        

        # ---------------------------------------------------------
        # 2. 如果你是要把 4 通道 (R, G1, G2, B) 拼回單通道 Bayer (H x W)
        # 這取決於你當初 PreprocessedCropDataset 是怎麼把 Bayer 切成 4 通道的：
        # 假設通道 0=R, 通道 1=G1, 通道 2=G2, 通道 3=B
        # 這裡示範如何把它們還原成一張 (H*2, W*2) 的完整 Bayer 影像：
        # ---------------------------------------------------------
        H_half, W_half = output_np.shape[0], output_np.shape[1]
        bayer_h = H_half * 2
        bayer_w = W_half * 2
        bayer_img = np.zeros((bayer_h, bayer_w), dtype=np.float32)

        bayer_img[0::2, 0::2] = output_np[:, :, 0]  # R
        bayer_img[0::2, 1::2] = output_np[:, :, 1]  # G1
        bayer_img[1::2, 0::2] = output_np[:, :, 2]  # G2
        bayer_img[1::2, 1::2] = output_np[:, :, 3]  # B

        # cv2.imshow("Bayer Image", bayer_img)
        # cv2.waitKey(0)
        # cv2.destroyAllWindows()
        # show_image(bayer_img, title="Bayer Image")

        # 3. 反向 Gamma 還原（回到線性空間）
        # 因為訓練時做了 pow(x, 1/1.8)，推論出來後要做 pow(x, 1.8) 還原線性亮度
        bayer_linear = np.power(np.clip(bayer_img, 0.0, 1.0), 1.8)

        # 6. 轉 16-bit 進行 Demosaic (對應你 C++ 的 demosaic)
        raw_16u = (np.clip(bayer_linear, 0.0, 1.0) * 65535.0).astype(np.uint16)
        bgr16u = cv2.cvtColor(raw_16u, cv2.COLOR_BayerRG2RGB)  # 輸出其實是 BGR
        bgr_linear = bgr16u.astype(np.float32) / 65535.0

        # 7. 直接套用 process_raw 回傳的專屬 ccm (對應你 C++ 的 colorCorrection)
        rgb_linear = cv2.cvtColor(bgr_linear, cv2.COLOR_BGR2RGB)

        ccm = np.array(
            [
                [1.97123, -0.678922, -0.292305],
                [-0.291048, 1.7484, -0.457353],
                [0.0205128, -0.538037, 1.51752],
            ],
            dtype=np.float32,
        )
        rgb_ccm = cv2.transform(rgb_linear, ccm)
        rgb_ccm = np.maximum(rgb_ccm, 0.0)  # 只防護負數，不限制上限

        
        # 5. 套用 Gamma (1.8) 與 Sharpening (0.5)
        gamma = 1.8
        rgb_gamma = np.power(np.maximum(rgb_ccm, 0.0), 1.0 / gamma)

        sharpening_level = 0.5
        blurred = cv2.GaussianBlur(rgb_gamma, (0, 0), 3)
        rgb_gamma = cv2.addWeighted(
            rgb_gamma, 1 + sharpening_level, blurred, -sharpening_level, 0
        )
        rgb_gamma = np.clip(rgb_gamma, 0.0, 1.0)

        bgr_gamma = cv2.cvtColor(rgb_gamma, cv2.COLOR_RGB2BGR)
        # cv2.imshow("BGR CCM", bgr_gamma)
        # cv2.waitKey(0)
        # cv2.destroyAllWindows()


        # # -----------------------Test Output-----------------------------
        # # 1. 搬到 CPU、拿掉 Batch 維度，並轉成 NumPy 陣列
        # output_tensor_cpu = output.squeeze(0).detach().cpu()
        # output_np_rgb = output_tensor_cpu.numpy()  # 此時形狀為 (3, H, W)

        # # 2. 轉換維度從 (3, H, W) 變成 (H, W, 3)，符合 OpenCV 與 plt.imshow 的要求
        # output_np_rgb = np.transpose(output_np_rgb, (1, 2, 0))

        # # 3. 如果你想用剛剛寫好的 show_image 看結果
        # # show_image(output_np_rgb)
        # output_np_bgr = cv2.cvtColor(output_np_rgb, cv2.COLOR_RGB2BGR)
        # cv2.imshow("Output Image", (output_np_bgr * 255).astype(np.uint8))
        # cv2.waitKey(0)
        # # -----------------------Test Output-----------------------------



        # --- 6. 後處理與防呆提亮 ---
        # 💡 關鍵修正：將模型輸出的 BGR 轉回標準的 RGB 格式
        # output = rgb_gamma.clamp(0, 1)

        # 準備儲存
        # output_tensor_cpu = output.squeeze(0).cpu()
        # output_tensor_cpu = output_tensor_cpu[[2, 1, 0], :, :]

        output_pil = transforms.ToPILImage()(rgb_gamma)

        save_path = os.path.join(save_dir, f"{short_unique_name}_pred.png")
        output_pil.save(save_path)

        # --- 7. ONNX 匯出與優化（僅在第一張圖執行一次） ---
        if i == 0:
            model_fp32 = "model_raw.onnx"
            model_fp32_opt = "model_optimized.onnx"
            model_int8 = "model_int8.onnx"

            torch.onnx.export(
                model,
                short_img,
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

            # # 動態量化 INT8
            # quantize_dynamic(
            #     model_input=model_fp32_opt,
            #     model_output=model_int8,
            #     weight_type=QuantType.QInt8,
            # )
            # print("✅ Quantization done. Saved to:", model_int8)

            # ***************************************************************************************
            # 靜態量化 INT8

            val_dataset = PreprocessedCropDataset("./data/raw/Sony/Sony_val_list.txt", "./data/raw/Sony/Val_Crops", mmap_mode="r")
            val_loader = DataLoader(val_dataset, batch_size=4, shuffle=False, num_workers=1, pin_memory=False, persistent_workers=True)

            calib_data_list = []
            max_samples = 32  # 收集約 32 個樣本做校準就足夠了
            count = 0

            model.eval()
            with torch.no_grad():
                for short_b_val, long_b_val, ratio_b_val in val_loader:
                    B, N, C, H, W = short_b_val.shape
                    
                    # 1. 展平 Crops
                    short_b_val = short_b_val.view(B * N, C, H, W)
                    
                    # 2. Ratio 對齊與廣播
                    ratio_b_val = ratio_b_val.to(device)
                    ratio_b_val = ratio_b_val.unsqueeze(1).expand(B, N).reshape(-1, 1, 1, 1)
                    
                    # 3. 移至裝置並做物理校正
                    short_b_val = short_b_val.to(device)
                    short_scaled_val = short_b_val * ratio_b_val
                    short_scaled_val = torch.clamp(short_scaled_val, min=1e-6)
                    
                    # 4. Gamma 壓縮（對齊模型實際接收的輸入特徵）
                    short_scaled_val_gamma = torch.pow(short_scaled_val, 1.0 / 1.8)
                    target_tensors = short_scaled_val_gamma[:32]

                    # 5. 轉成 CPU numpy 陣列，並逐個塞入清單
                    # 假設你的 ONNX 接受 batch size = 1 或是維持原狀，這裡示範拆成單張 (1, C, H, W)
                    for i in range(target_tensors.shape[0]):
                        img_np = target_tensors[i:i+1].cpu().numpy().astype(np.float32)
                        calib_data_list.append(img_np)
                        count += 1
                        if count >= max_samples:
                            break
                    if count >= max_samples:
                        break

            print(f"成功收集 {len(calib_data_list)} 筆經過完整前處理的校準樣本！")


            # 假設你的校準資料已經預先處理好並存成 shape 為 (1, C, H, W) 的 numpy float32 陣列清單
            calib_data = [np.random.rand(1, 4, 256, 256).astype(np.float32) for _ in range(30)] 
            dr = ISPDataReader(calib_data)

            quantize_static(
                model_input=model_fp32,
                model_output=model_int8,
                calibration_data_reader=dr,
                quant_format=ort.quantization.QuantFormat.QDQ,
                weight_type=QuantType.QInt8
            )
            print("INT8 model generated successfully!")

        # 測試前幾張就好
        if i >= 5:
            break

        print(f"🎉 測試與匯出流程全數完成！結果已儲存至: {save_dir}")