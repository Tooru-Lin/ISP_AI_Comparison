import os
import torch
from torch.utils.data import Dataset
import numpy as np
import re
from tqdm import tqdm  # 可選：用來顯示初始化載入進度



class PreprocessedCropDataset(Dataset):
  """讀取預先生成的 crops (short/long) 以及對應的 metadata txt 檔案

  txt 格式每行預期為: short_path long_path ISO_val F_val
  """

  def __init__(self, txt_path, crop_dir, mmap_mode=None):
    self.crop_dir = crop_dir
    self.mmap_mode = mmap_mode

    self.samples = []

    # 1. 讀取 txt 檔案並解析每一行的資訊
    with open(txt_path, "r", encoding="utf-8") as f:
      for line in f:
        line = line.strip()
        if not line:
          continue

        parts = line.split()
        if len(parts) >= 2:
          short_file_path = parts[0]
          long_file_path = parts[1]

          # 萃取原始檔名（不含副檔名）
          short_basename = os.path.basename(short_file_path)
          long_basename = os.path.basename(long_file_path)

          short_unique_name = os.path.splitext(short_basename)[0]
          long_unique_name = os.path.splitext(long_basename)[0]

          # 💡 關鍵修正：對應我們在預處理時組合的 pair_tag 命名規則
          pair_tag = f"{short_unique_name}_to_{long_unique_name}"

          # 計算該組的曝光放大倍率 (Ratio)
          t_short = self._extract_exposure_time(short_file_path)
          t_long = self._extract_exposure_time(long_file_path)
          ratio = t_long / t_short if t_short and t_short > 0 else 1.0

          self.samples.append({
              "short_name": f"short_{pair_tag}.npy",
              "long_name": f"long_{pair_tag}.npy",
              "ratio": ratio,
          })

  def _extract_exposure_time(self, path):
    """從檔名中萃取秒數 (例如 0.04s -> 0.04, 10s -> 10.0)"""
    match = re.search(r"_([\d\.]+)s\.", path)
    if match:
      return float(match.group(1))
    return 1.0

  def __len__(self):
    return len(self.samples)

  def __getitem__(self, idx):
    sample = self.samples[idx]

    short_path = os.path.join(self.crop_dir, sample["short_name"])
    long_path = os.path.join(self.crop_dir, sample["long_name"])

    # 讀取 .npy (支援 mmap 加速)
    short_crops = np.load(short_path, mmap_mode=self.mmap_mode)
    long_crops = np.load(long_path, mmap_mode=self.mmap_mode)

    # 轉換成 Tensor 並調整 Dimension (N, H, W, C) -> (N, C, H, W)
    short_tensor = torch.from_numpy(short_crops).permute(0, 3, 1, 2).float()
    long_tensor = torch.from_numpy(long_crops).permute(0, 3, 1, 2).float()

    # 回傳曝光放大倍率 (Ratio)
    ratio = torch.tensor(sample["ratio"], dtype=torch.float32)

    return short_tensor, long_tensor, ratio