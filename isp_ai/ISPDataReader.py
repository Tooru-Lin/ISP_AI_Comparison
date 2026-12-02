import numpy as np
import onnxruntime as ort
from onnxruntime.quantization import CalibrationDataReader, quantize_static, QuantType

class ISPDataReader(CalibrationDataReader):
    def __init__(self, calibration_data_list):
        self.enum_data = iter(calibration_data_list)

    def get_next(self):
        try:
            # 每次返回一個batch的dict，對應你的onnx input name
            return {"input": next(self.enum_data)}
        except StopIteration:
            return None