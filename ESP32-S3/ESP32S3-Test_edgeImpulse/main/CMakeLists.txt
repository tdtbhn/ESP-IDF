idf_component_register(SRCS "main.cpp"
    INCLUDE_DIRS 
        "."
        "../edge-impulse-sdk"
        "../model-parameters"
        "../tflite-model"
    REQUIRES edge-impulse-sdk model-parameters tflite-model
)
