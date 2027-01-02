# 專案名稱
ISP_AI_Comparison

---

## 📌 開發環境
- 作業系統：Windows
- 程式語言：C++, C#, python 

---

## 🗂 版本更新紀錄
| 版號 | 更新內容 | 日期 |
|:--------|:------------|------:|
| v0.0.39.0102 | 1. Fix memory leaking <br> | 2027/01/02 |
| v0.0.38.1231 | 1. Fix wrong timing<br>2. Fix Onnx Runtime mismatch <br> | 2026/12/31 |
| v0.0.37.1230 | 1. Add quantitative Metrics in C# UI<br> | 2026/12/30 |
| v0.0.36.1230 | 1. Fix timing estimate problem in isp_gpu_context<br> | 2026/12/30 |
| v0.0.35.1230 | 1. Successfully run cuda_isp and TensorRT on Jetson stream<br> | 2026/12/30 |
| v0.0.34.1226 | 1. Successfully run cuda_isp on C# UI<br> | 2026/12/26 |
| v0.0.33.1224 | 1. Successfully run entire cuda_isp and estimate computing time in traditional_isp module<br> | 2026/12/24 |
| v0.0.32.1223 | 1. Add gpu_isp functions in isp_traditional(except Denoise)<br> | 2026/12/23 |
| v0.0.31.1222 | 1. Successfully Run TensorRT<br> | 2026/12/22 |
| v0.0.30.1222 | 1. Add applying TensorRT functions<br> | 2026/12/22 |
| v0.0.29.1221 | 1. Add TensorRT build_raw_engine<br> | 2026/12/21 |
| v0.0.28.1221 | 1. Fix Red channel shift<br> | 2026/12/21 |
| v0.0.27.1216 | 1. Fix Red channel shift<br> | 2026/12/16 |
| v0.0.26.1216 | 1. Seperate Cam and CamController<br> | 2026/12/16 |
| v0.0.25.1215 | 1. Make Normalization an option function<br> | 2026/12/15 |
| v0.0.24.1214 | 1. Streaming Success<br> | 2026/12/14 |
| v0.0.23.1214 | 1. Fix Zaro Output in Cam Dummy<br> | 2026/12/14 |
| v0.0.22.1214 | 1. Fix external C Mat processing<br> | 2026/12/14 |
| v0.0.21.1213 | 1. Successfully Run Dummy ISP in Cam<br> | 2026/12/13 |
| v0.0.20.1213 | 1. Fix modelPath problem<br> | 2026/12/13 |
| v0.0.19.1213 | 1. Add Cam Dummy ISP<br> | 2026/12/13 |
| v0.0.18.1212 | 1. Fix missing return in measure function。<br> | 2026/12/12 |
| v0.0.17.1212 | 1. 新增 traditional CMakeLists。<br> | 2026/12/12 |
| v0.0.16.1212 | 1. 新增 Measure Function 直接算整個ISP。<br> | 2026/12/12 |
| v0.0.15.1210 | 1. Add Linus GStreamer。<br> | 2026/12/10 |
| v0.0.14.1208 | 1. Fix memory leaking。<br> | 2026/12/08 |
| v0.0.13.1207 | 1. Optimize ccm and gamma applying process。<br> | 2026/12/07 |
| v0.0.12.1207 | 1. Using CharbonnierLoss。<br> | 2026/12/07 |
| v0.0.11.1205 | 1. Update Model。<br> | 2026/12/05 |
| v0.0.10.1202 | 1. 只在ISP最後才把負數clamp。<br> | 2026/12/02 |
| v0.0.9.1121 | 1. 將 Unet 改為輸入256輸出512的upsample。<br>2. 重新訓練模型。<br> | 2026/11/21 |
| v0.0.8.0907 | 1. 修正CCM錯帶成cam_srgb造成的色偏。<br>2. 將沒有用到的流程從 UI 隱藏。<br> | 2026/09/07 |
| v0.0.7.0902 | 1. ccm改以cam_rgb替換修正色偏。<br> | 2026/09/02 |
| v0.0.6.0902 | 1. 將Int8_Model改為Fp16改善計算速度。<br>2. 修正Cudnn版本使其使用GPU運行。<br> | 2026/09/02 |
| v0.0.5.0829 | 1. 重新使用加入Gamma後的Loss訓練模型。<br>2. 使用onnxruntime取代opencv_dnn修正無法跑int8_Model問題。<br>3. 加入使用Cuda_13.3.1和Cudnn_9.25.0環境。 | 2026/08/29 |
| v0.0.4.0820 | 1. 可成功套用ONNX模型。<br>2. 修正 Controller 套用錯誤的 ComboBox 參數問題。 | 2026/08/20 |
| v0.0.3.0308 | 1. 新增 Controller 控制算法和參數。<br>2. UI更新至可以切換None, Default。 | 2026/03/08 |
| v0.0.2.0222 | 1. 將 Traditional Algo 包成 DLL。<br>2. 將 Traditional Algo DLL 初步整合至 UI 並測試。 | 2026/02/22 |
| v0.0.1.1214 | 1. 初始版本。 | 2025/12/14 |