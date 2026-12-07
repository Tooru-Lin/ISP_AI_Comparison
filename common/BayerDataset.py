import glob
import re
from tkinter import Image
import os

# 允許重複初始化 OpenMP 執行時期（必須在 import torch 或 cv2 之前設定）
os.environ["KMP_DUPLICATE_LIB_OK"] = "TRUE"

import cv2
import torch
from torch.utils.data import Dataset
import numpy as np
import rawpy
import sys
import random
from tqdm import tqdm
sys.path.append(os.path.abspath(os.path.join(os.path.dirname(__file__), '..')))
from common.common_func import show_image, show_two_images, show_three_images, show_four_images
from PIL import Image


class BayerDataset(Dataset):
    def __init__(self, txt_path, base_dir=".", black=512, white=16383, cam_mul=[1976, 1024, 2316, 1024], crop_size=512, num_crops=4):
        """
        txt_path: RAW 檔案列表文字檔，每行格式：
                  ./Sony/short/00001_00_0.04s.ARW ./Sony/long/00001_00_10s.ARW ISO200 F8
        base_dir: RAW 檔案根目錄
        black, white: 黑白電平
        cam_mul: 相機 AWB multiplier (R, G1, B, G2)
        """
        if not os.path.exists(txt_path):
            raise FileNotFoundError(f"找不到檔案: {txt_path}")

        # self.black = black
        # self.white = white
        # self.cam_mul = cam_mul
        # self.base_dir = base_dir
        # self.pairs = []
        # self.crop_size = crop_size
        # self.num_crops = num_crops

        with open(txt_path, "r", encoding="utf-8") as f:
            lines = f.readlines()
        for line in lines:
            parts = line.strip().split()
            if len(parts) < 2:
                continue
            short_path = os.path.join(base_dir, "data/raw/Sony", parts[0])
            long_path = os.path.join(base_dir, "data/raw/Sony", parts[1])
            self.pairs.append((short_path, long_path))

    def __len__(self):
        return len(self.pairs)

    @staticmethod
    def readRaw(raw_path):
        """讀 RAW、黑白電平 normalize、AWB 增益、並使用 C++ 同步的專屬 CCM"""
        try:
            with rawpy.imread(raw_path) as raw:
                raw_image = raw.raw_image_visible.astype(np.float32)

                # 1. 取得該張 RAW 專屬的白平衡增益
                cam_mul = raw.camera_whitebalance

        except rawpy.LibRawError as e:
            print(f"Rawpy decode error in {raw_path}: {e}")
            return None, None
        except Exception as e:
            print(f"Unexpected error processing {raw_path}: {e}")
            cam_mul = [1.0, 1.0, 1.0, 1.0]

        # 2. 💡 直接套用從 C++ 實際印出、專屬於該相機資料集的 3x3 CCM 矩陣
        ccm = np.array(
            [
                [1.97123, -0.678922, -0.292305],
                [-0.291048, 1.7484, -0.457353],
                [0.0205128, -0.538037, 1.51752],
            ],
            dtype=np.float32,
        )

        return raw_image, cam_mul, ccm

    
    def preProcess(raw_image, black=512, white=16383, cam_mul=[1976, 1024, 2316, 1024]):

        # 3. 黑白電平 normalize
        raw32 = (raw_image - black) / (white - black)
        # raw32 = np.clip(raw32, 0.0, None)
        raw32 = np.maximum(raw32, 1e-5)
        
        # 4. AWB 增益防禦與正規化 (以綠色 G 作為基準 1.0)
        if (
            not cam_mul
            or len(cam_mul) < 4
            or sum(cam_mul[:4]) == 0
            or cam_mul[1] == 0
        ):
            cam_mul_normalized = [1.0, 1.0, 1.0, 1.0]
        else:
            r_gain, g_gain1, b_gain, g_gain2 = (
                cam_mul[0],
                cam_mul[1],
                cam_mul[2],
                cam_mul[3],
            )
            g_ref = g_gain1 if g_gain1 > 0 else 1024.0
            cam_mul_normalized = [
                r_gain / g_ref,
                g_gain1 / g_ref,
                g_gain2 / g_ref,
                b_gain / g_ref,
            ]

        # 5. 拆通道 (4 channels)
        h, w = raw32.shape
        ch_R = raw32[0:h:2, 0:w:2] * cam_mul_normalized[0]
        ch_G1 = raw32[0:h:2, 1:w:2] * cam_mul_normalized[1]
        ch_G2 = raw32[1:h:2, 0:w:2] * cam_mul_normalized[2]
        ch_B = raw32[1:h:2, 1:w:2] * cam_mul_normalized[3]

        # 6. Clip 0~1
        # ch_R = np.clip(ch_R, 0.0, 1.0)
        # ch_G1 = np.clip(ch_G1, 0.0, 1.0)
        # ch_G2 = np.clip(ch_G2, 0.0, 1.0)
        # ch_B = np.clip(ch_B, 0.0, 1.0)

        # 7. 合成 4 通道影像 (H/2, W/2, 4)
        raw4ch = np.stack([ch_R, ch_G1, ch_G2, ch_B], axis=-1)

        return raw4ch


    # def process_raw(raw_path, black=512, white=16383):
    #     """讀 RAW、黑白電平 normalize、AWB、clip"""
    #     with rawpy.imread(raw_path) as raw:
    #         raw_image = raw.raw_image_visible.astype(np.float32)

    #         # 💡 1. 關鍵核心：直接從這張 RAW 檔讀取專屬的白平衡乘數 (R, G1, B, G2 或對應順序)
    #         # raw.camera_white_balance_multipliers 通常會回傳 4 個數值 (R, G, B, G) 或者是對應通道係數
    #         cam_mul = raw.camera_whitebalance

    #     # 黑白電平 normalize
    #     raw32 = (raw_image - black) / (white - black)
    #     raw32 = np.clip(raw32, 0.0, 1.0)

    #     # 2. AWB multiplier 正規化 (以綠色 G 作為基準 1.0)
    #     # 注意：rawpy 的 white_balance_multipliers 順序通常是 [R, G, B, G] 或 [R, G, B]
    #     # 為了保險起見，我們做個簡單防護，確保它有 4 個分量
    #     if len(cam_mul) >= 4:
    #         r_gain, g_gain1, b_gain, g_gain2 = (
    #             cam_mul[0],
    #             cam_mul[1],
    #             cam_mul[2],
    #             cam_mul[3],
    #         )
    #     else:
    #         # 萬一只有 3 個或預設情況的防護
    #         r_gain, g_gain1, b_gain, g_gain2 = cam_mul[0], cam_mul[1], cam_mul[2], cam_mul[1]

    #     g_ref = g_gain1 if g_gain1 > 0 else 1024.0
    #     cam_mul_normalized = [
    #         r_gain / g_ref,  # R
    #         g_gain1 / g_ref,  # G1
    #         g_gain2 / g_ref,  # G2
    #         b_gain / g_ref,  # B
    #     ]

    #     # 4. 拆通道 (4 channels)
    #     h, w = raw32.shape
    #     ch_R  = raw32[0:h:2, 0:w:2] * cam_mul_normalized[0]  # R
    #     ch_G1 = raw32[0:h:2, 1:w:2] * cam_mul_normalized[1]  # G1
    #     ch_G2 = raw32[1:h:2, 0:w:2] * cam_mul_normalized[2]  # G2
    #     ch_B  = raw32[1:h:2, 1:w:2] * cam_mul_normalized[3]  # B

    #     # 5. Clip 0~1
    #     ch_R  = np.clip(ch_R, 0.0, 1.0)
    #     ch_G1 = np.clip(ch_G1, 0.0, 1.0)
    #     ch_G2 = np.clip(ch_G2, 0.0, 1.0)
    #     ch_B = np.clip(ch_B, 0.0, 1.0)

    #     # 6. 合成 4 通道影像 (H/2, W/2, 4)
    #     raw4ch = np.stack([ch_R, ch_G1, ch_G2, ch_B], axis=-1)
    #     return raw4ch

    # def random_crop(self, img):
    #     """從 4 channel raw 影像隨機 crop"""
    #     H, W, C = img.shape
    #     ch = self.crop_size
    #     if H <= ch or W <= ch:
    #         # 如果圖比 crop 小就直接 return 原圖
    #         return img
    #     top = random.randint(0, H - ch)
    #     left = random.randint(0, W - ch)
    #     crop = img[top:top+ch, left:left+ch, :]
    #     return crop
    
    # def __getitem__(self, idx):
    #     short_path, long_path = self.pairs[idx]
    #     short_img = self.process_raw(short_path)  # 4 通道 Bayer
    #     long_img  = self.process_raw(long_path)   # 4 通道 Bayer

    #     short_crops = []
    #     long_crops  = []

    #     for _ in range(self.num_crops):
    #         # 隨機 crop
    #         short_crop = self.random_crop(short_img)
    #         long_crop  = self.random_crop(long_img)

    #         # -----------------------------
    #         # 轉成 torch Tensor
    #         # -----------------------------
    #         # short: 4 通道 Bayer
    #         short_tensor = torch.from_numpy(short_crop).permute(2,0,1).float()  # C x H x W

    #         # long: Bayer → RGB 3通道
    #         long_rgb = np.stack([
    #             long_crop[:,:,0],                    # R
    #             (long_crop[:,:,1] + long_crop[:,:,2])/2,  # G = G1+G2 平均
    #             long_crop[:,:,3]                     # B
    #         ], axis=-1)
    #         long_tensor = torch.from_numpy(long_rgb).permute(2,0,1).float()  # C x H x W

    #         short_crops.append(short_tensor)
    #         long_crops.append(long_tensor)

    #     # 堆成 tensor: N x C x H x W
    #     short_crops_tensor = torch.stack(short_crops, dim=0)
    #     long_crops_tensor  = torch.stack(long_crops, dim=0)

    #     return short_crops_tensor, long_crops_tensor
    


# txt_path = "C:/Users/eevo1/OneDrive/Desktop/ISP_AI_Comparison/data/raw/Sony/Sony_train_list.txt"
# with open(txt_path, "r", encoding="utf-8") as f:
#     lines = f.readlines()



# crop_size=256
# num_crops=10
# crop_h = crop_w = crop_size

# for line in tqdm(lines):
#     parts = line.strip().split()
#     if len(parts) < 2:
#         continue

#     short_path = os.path.join("./data/raw/Sony", parts[0])
#     long_path  = os.path.join("./data/raw/Sony", parts[1])
#     output_dir = "C:/Users/eevo1/OneDrive/Desktop/ISP_AI_Comparison/data/raw/Sony/Train_Crops"

#     # 1. 取得專屬於這個短曝光的唯一檔名（保留快門時間，例如 00001_00_0.04s）
#     short_unique_name = os.path.splitext(os.path.basename(short_path))[0]
#     long_unique_name = os.path.splitext(os.path.basename(long_path))[0]

#     # 💡 關鍵修正：如果長曝光是共用的，我們可以用「短_長」組合成唯一的檔案名稱，
#     # 這樣就算多個短曝光對應同一個長曝光，也不會互相覆蓋！
#     pair_tag = f"{short_unique_name}_to_{long_unique_name}"

#     # 讀取 RAW 並做前處理
#     raw_short, cam_mul_short, ccm_short = BayerDataset.readRaw(short_path)
#     raw_long, cam_mul_long, ccm_long = BayerDataset.readRaw(long_path)

    
#     raw4ch_short = BayerDataset.preProcess(raw_short, black=512, white=16383, cam_mul=cam_mul_long)
#     raw4ch_long = BayerDataset.preProcess(raw_long, black=512, white=16383, cam_mul=cam_mul_long)


#     H_half, W_half, C = raw4ch_short.shape

#     # ==========================================
#     # 💡 長曝光 (Long) 的完整 ISP 終端管線 (GT 製作)
#     # ==========================================
#     # with rawpy.imread(long_path) as raw:
#     #     long_full = (
#     #         raw.postprocess(
#     #             use_camera_wb=True,
#     #             half_size=False,  # 保持滿解析度 (H x W)
#     #             no_auto_bright=True,
#     #             output_bps=16,
#     #         ).astype(np.float32)
#     #         / 65535.0
#     #     )


#     # 1. 直接用原本的 process_raw 讀取長曝光 (GT 不需要乘放大 ratio，故 ratio=1.0)

#     # if long_raw4ch is None:
#     #     continue  # 防呆跳過錯誤檔案

#     # # 2. 將 4 通道 (H/2, W/2, 4) 重新交錯組合回滿解析度的 2D Bayer 陣列 (H, W)
#     # # 這樣就直接帶有已經乘好的 AWB 增益了！
#     # h_half, w_half, _ = long_raw4ch.shape
#     # H, W = h_half * 2, w_half * 2

#     # raw_full_wb = np.zeros((H, W), dtype=np.float32)
#     # raw_full_wb[0:H:2, 0:W:2] = long_raw4ch[:, :, 0]  # R
#     # raw_full_wb[0:H:2, 1:W:2] = long_raw4ch[:, :, 1]  # G1
#     # raw_full_wb[1:H:2, 0:W:2] = long_raw4ch[:, :, 2]  # G2
#     # raw_full_wb[1:H:2, 1:W:2] = long_raw4ch[:, :, 3]  # B

#     # # 3. 轉 16-bit 進行 Demosaic (對應你 C++ 的 demosaic)
#     # raw_16u = (np.clip(raw_full_wb, 0.0, 1.0) * 65535.0).astype(np.uint16)
#     # bgr16u = cv2.cvtColor(raw_16u, cv2.COLOR_BayerRG2RGB)  # 輸出其實是 BGR
#     # bgr_linear = bgr16u.astype(np.float32) / 65535.0

#     # # 4. 直接套用 process_raw 回傳的專屬 ccm (對應你 C++ 的 colorCorrection)
#     # rgb_linear = cv2.cvtColor(bgr_linear, cv2.COLOR_BGR2RGB)
#     # rgb_ccm = cv2.transform(rgb_linear, ccm)
#     # rgb_ccm = np.maximum(rgb_ccm, 0.0)  # 只防護負數，不限制上限

#     # # bgr_ccm = cv2.cvtColor(rgb_ccm, cv2.COLOR_RGB2BGR)
#     # # cv2.imshow("BGR CCM", bgr_ccm)
#     # # cv2.waitKey(0)
#     # # cv2.destroyAllWindows()


#     # # 5. 套用 Gamma (1.8) 與 Sharpening (0.5)
#     # gamma = 1.8
#     # rgb_gamma = np.power(np.maximum(rgb_ccm, 0.0), 1.0 / gamma)

#     # sharpening_level = 0.5
#     # blurred = cv2.GaussianBlur(rgb_gamma, (0, 0), 3)
#     # long_full = cv2.addWeighted(
#     #     rgb_gamma, 1 + sharpening_level, blurred, -sharpening_level, 0
#     # )
#     # long_full = np.clip(long_full, 0.0, 1.0)


#     # show_image(short_img)
#     # long_full_bgr = cv2.cvtColor(long_full, cv2.COLOR_RGB2BGR)
#     # show_image(long_full_bgr)



#     crops_short = []
#     crops_long = []
#     for _ in range(num_crops):
#         max_y = H_half - crop_h
#         max_x = W_half - crop_w

#         if max_y <= 0 or max_x <= 0:
#             continue

#         # 確保取得偶數座標，保護 RGGB 相位
#         y = np.random.randint(0, max_y + 1)
#         x = np.random.randint(0, max_x + 1)
#         y = (y // 2) * 2
#         x = (x // 2) * 2
        
#         # 同步裁切短曝光 (輸入維持原本的 4 通道 Bayer 或線性 RAW)
#         short_crop = raw4ch_short[y : y + crop_h, x : x + crop_w, :]
#         crops_short.append(short_crop)

        
#         # ... 座標計算與裁切 ...
#         # y_full = y * 2
#         # x_full = x * 2
#         # full_crop_size = crop_h * 2  # 長曝光是短曝光的兩倍解析度

#         # long_crop = long_full[
#         #     y_full : y_full + full_crop_size, x_full : x_full + full_crop_size, :
#         # ]
#         long_crop = raw4ch_long[y : y + crop_h, x : x + crop_w, :]

#         # sharpening_level = 0.3
#         # blurred = cv2.GaussianBlur(long_crop, (0, 0), 3)
#         # long_rgb = cv2.addWeighted(
#         #     long_crop, 1 + sharpening_level, blurred, -sharpening_level, 0
#         # )
#         # long_rgb = np.clip(long_rgb, 0.0, 1.0)

#         # 💡 關鍵：將 512 x 512 高品質縮小回 256 x 256，完美對齊 U-Net 輸出維度！
#         # long_rgb_resized = cv2.resize(
#         #     long_rgb, (crop_w, crop_h), interpolation=cv2.INTER_AREA
#         # )
#         crops_long.append(long_crop)


#         # 2. 獨立存檔
#     np.save(os.path.join(output_dir, f"short_{pair_tag}.npy"), np.array(crops_short))
#     np.save(os.path.join(output_dir, f"long_{pair_tag}.npy"), np.array(crops_long))




# ---------------------------------------------------------------------------------------




# # 請替換成你其中一張真實的長曝光 RAW 檔路徑
# test_long_path = r"C:\Users\eevo1\OneDrive\Desktop\ISP_AI_Comparison\data\raw\Sony\Sony\long\00001_00_10s.ARW"  # 👈 依實際路徑調整
# with rawpy.imread(test_long_path) as raw:
#     long_rgb = raw.postprocess(
#       use_camera_wb=True,
#       half_size=False,  # 保持原始高解析度
#       no_auto_bright=True,
#       output_bps=16,  # 輸出 16-bit 保持細節
#   ).astype(np.float32) / 65535.0
# output_image = (long_rgb * 255.0).astype(np.uint8)
# # RGB 轉 BGR 給 OpenCV 存檔
# output_image_bgr = cv2.cvtColor(output_image, cv2.COLOR_RGB2BGR)

# output_filename = "test_output_rgb.png"
# cv2.imwrite(output_filename, output_image_bgr)
# print(f"🎉 測試完畢！已成功輸出驗證圖片至: {output_filename}")
# print("   請打開該圖片檢查色彩與銳利度是否正常。")

# black = 512
# white = 16383

# print("1. 正在讀取並前處理 RAW...")
# long_img, ccm = BayerDataset.process_raw(test_long_path, black, white)

# if long_img is not None:
#     print(f"   RAW 讀取成功！Shape: {long_img.shape}")
#     print(f"   CCM 矩陣:\n {ccm}")

#     # 2. 將 4 通道 Bayer 合成為 3 通道 RGB
#     long_rgb = np.stack(
#         [
#             long_img[:, :, 0],  # R
#             (long_img[:, :, 1] + long_img[:, :, 2]) / 2,  # G
#             long_img[:, :, 3],  # B
#         ],
#         axis=-1,
#     ).astype(np.float32)

#     print("2. 套用 CCM (色彩校正)...")
#     h_c, w_c, _ = long_rgb.shape
#     rgb_flat = long_rgb.reshape(-1, 3)
#     h_c, w_c, _ = long_rgb.shape

#     # 1. 確保 reshape 後的維度和資料型態絕對乾淨 (contiguous float32)
#     rgb_flat = np.ascontiguousarray(long_rgb.reshape(-1, 3), dtype=np.float32)
#     ccm_t = np.ascontiguousarray(ccm.T, dtype=np.float32)

#     # 2. 如果資料量真的太大（300萬畫素），分批矩陣相乘可以徹底避開瞬間記憶體爆衝
#     batch_size = 500000
#     rgb_corrected_list = []

#     for i in range(0, rgb_flat.shape[0], batch_size):
#         batch = rgb_flat[i : i + batch_size]
#         # 矩陣相乘
#         corrected_batch = np.dot(batch, ccm_t)
#         rgb_corrected_list.append(corrected_batch)

#     # 3. 合併並還原形狀
#     rgb_corrected = np.concatenate(rgb_corrected_list, axis=0)
#     long_rgb = rgb_corrected.reshape(h_c, w_c, 3)
#     long_rgb = np.clip(long_rgb, 0.0, 1.0)

#     print("3. 套用 Gamma 2.2 Tone Mapping...")
#     gamma = 2.2
#     long_rgb = np.power(np.maximum(long_rgb, 0.0), 1.0 / gamma)
#     long_rgb = np.clip(long_rgb, 0.0, 1.0)

#     print("4. 套用 Sharpening (Unsharp Mask)...")
#     sharpening_level = 0.5
#     blurred = cv2.GaussianBlur(long_rgb, (0, 0), 3)
#     long_rgb = cv2.addWeighted(
#         long_rgb, 1 + sharpening_level, blurred, -sharpening_level, 0
#     )
#     long_rgb = np.clip(long_rgb, 0.0, 1.0)

#     # 5. 存檔檢視 (OpenCV 預期 BGR，且數值範圍 0~255)
#     output_image = (long_rgb * 255.0).astype(np.uint8)
#     # RGB 轉 BGR 給 OpenCV 存檔
#     output_image_bgr = cv2.cvtColor(output_image, cv2.COLOR_RGB2BGR)

#     output_filename = "test_output_rgb.png"
#     cv2.imwrite(output_filename, output_image_bgr)
#     print(f"🎉 測試完畢！已成功輸出驗證圖片至: {output_filename}")
#     print("   請打開該圖片檢查色彩與銳利度是否正常。")
# else:
#     print("❌ 測試失敗：無法讀取指定的 RAW 檔，請檢查路徑。")