import tensorrt as trt

ONNX_PATH = "../model_fp16.onnx"
ENGINE_PATH = "../BuildEngine/model_fp16.engine"

MIN_HW = (240, 320)   # 640 x 480
OPT_HW = (288, 384)   # 768 x 576
MAX_HW = (384, 512)   # 1024 x 768

logger = trt.Logger(trt.Logger.WARNING)
builder = trt.Builder(logger)
network = builder.create_network(0)
parser = trt.OnnxParser(network, logger)

with open(ONNX_PATH, "rb") as f:
    if not parser.parse(f.read()):
        for i in range(parser.num_errors):
            print("ERR:", parser.get_error(i))
        raise RuntimeError("ONNX parse failed")

profile = builder.create_optimization_profile()
input_name = network.get_input(0).name
profile.set_shape(
    input_name,
    min=(1, 4, MIN_HW[0], MIN_HW[1]),
    opt=(1, 4, OPT_HW[0], OPT_HW[1]),
    max=(1, 4, MAX_HW[0], MAX_HW[1]),
)

config = builder.create_builder_config()
config.add_optimization_profile(profile)
config.set_memory_pool_limit(trt.MemoryPoolType.WORKSPACE, 2 * 1024 * 1024 * 1024)

if hasattr(trt.BuilderFlag, "FP16") and builder.platform_has_fast_fp16:
    config.set_flag(trt.BuilderFlag.FP16)

serialized = builder.build_serialized_network(network, config)
if serialized is None:
    raise RuntimeError("Engine build failed")

with open(ENGINE_PATH, "wb") as f:
    f.write(serialized)

print("Saved:", ENGINE_PATH)