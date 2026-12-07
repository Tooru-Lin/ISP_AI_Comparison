import numpy as np
import onnxruntime as ort
from onnxruntime.quantization import CalibrationDataReader, quantize_static, QuantType

class RealISPDataReader(ort.quantization.CalibrationDataReader):
    def __init__(self, dataloader_or_list):
        self.data = dataloader_or_list
        self.enum_data = iter(self.data)

    def get_next(self):
        try:
            # 必須回傳字典格式：{"input_tensor_name": numpy_array}
            batch = next(self.enum_data)
            return {"input": batch}  # 請將 "input" 替換為你 ONNX 模型實際的輸入節點名稱
        except StopIteration:
            return None

    def rewind(self):
        self.enum_data = iter(self.data)