#include "AI_Engine.h"
#include "Global_Config.h"
#include "esp_log.h"
#include "tensorflow/lite/c/common.h"
#include "tensorflow/lite/micro/micro_interpreter.h"
#include "tensorflow/lite/micro/micro_mutable_op_resolver.h"
#include "tensorflow/lite/schema/schema_generated.h"
#include "Model_WaterMeter_ResNet_251206.h"

static const char *TAG_AI = "AI_ENGINE";

namespace
{
    const tflite::Model *Global_Model = nullptr;
    tflite::MicroInterpreter *Global_Interpreter = nullptr;
    TfLiteTensor *Input_Tensor = nullptr;
    TfLiteTensor *Output_Tensor = nullptr;

    // create tensor arena static array
    static uint8_t Tensor_Arena_Array[TENSOR_ARENA_SIZE];
}

/**
 * @brief funtion use to initialize AI Engine
 * @details this funtion will load model, define ops, build interpreter and allocate tensors
 * @return true
 * @return false
 */
bool Init_AI_Engine(void)
{
    // 1. Load Model
    Global_Model = tflite::GetModel(water_meter_model);
    if (Global_Model->version() != TFLITE_SCHEMA_VERSION)
    {
        // ESP_LOGE(TAG_AI, "Model Schema Mismatch!");
        return false;
    }

    // 2. Define Ops (add necessary operators)
    static tflite::MicroMutableOpResolver<20> Op_Resolver;
    Op_Resolver.AddConv2D(); // Convolutional Layer
    Op_Resolver.AddTanh();
    // Op_Resolver.AddDepthwiseConv2D();
    Op_Resolver.AddRelu();           // Activation Layer
    Op_Resolver.AddRelu6();          // Activation Layer
    Op_Resolver.AddAdd();            // Addition Layer
    Op_Resolver.AddPad();            // Padding Layer
    Op_Resolver.AddMean();           // Mean Pooling Layer
    Op_Resolver.AddSoftmax();        // Output Activation Layer
    Op_Resolver.AddQuantize();       // Quantization Layer
    Op_Resolver.AddDequantize();     // Dequantization Layer
    Op_Resolver.AddMaxPool2D();      // Max Pooling Layer
    Op_Resolver.AddAveragePool2D();  // Average Pooling Layer
    Op_Resolver.AddResizeBilinear(); // Resize Layer
    Op_Resolver.AddReshape();        // Reshape Layer
    Op_Resolver.AddFullyConnected(); // Fully Connected Layer

    // 3. Build Interpreter
    static tflite::MicroInterpreter Static_Interpreter(
        Global_Model, Op_Resolver, Tensor_Arena_Array, TENSOR_ARENA_SIZE);

    Global_Interpreter = &Static_Interpreter;

    // 4. Allocate Tensors
    if (Global_Interpreter->AllocateTensors() != kTfLiteOk)
    {
        // ESP_LOGE(TAG_AI, "Allocate Tensors Failed!");
        return false;
    }

    // 5. Get Input/Output Pointers
    Input_Tensor = Global_Interpreter->input(0);
    Output_Tensor = Global_Interpreter->output(0);
    if (Input_Tensor == nullptr || Output_Tensor == nullptr)
    {
        // ESP_LOGE(TAG_AI, "Get Input/Output Tensor Failed!");
        return false;
    }

    ESP_LOGI(TAG_AI, "Input type = %d", Input_Tensor->type);
    ESP_LOGI(TAG_AI, "Output type = %d", Output_Tensor->type);

    ESP_LOGI(TAG_AI, "Input scale = %f", Input_Tensor->params.scale);
    ESP_LOGI(TAG_AI, "Input zp = %d", Input_Tensor->params.zero_point);

    ESP_LOGI(TAG_AI, "Output scale = %f", Output_Tensor->params.scale);
    ESP_LOGI(TAG_AI, "Output zp = %d", Output_Tensor->params.zero_point);

    return true;
}

/**
 * @brief function to run inference on a single digit image
 * @details this function will copy input data to input tensor, run inference and process output data
 * @param Input_Image_Data -> pointer to input image data (uint8_t array)
 * @param Output_Class  -> pointer to store predicted class
 * @param Output_Probability -> pointer to store predicted probability
 * @return true  -> if inference is successful
 * @return false  -> if inference fails
 */
bool Run_Inference_Single_Digit(const uint8_t *Input_Image_Data, int *Output_Class, float *Output_Probability)
{
    if (Global_Interpreter == nullptr) // check if interpreter is initialized
        return false;

    // copy input data to input tensor
    memcpy(Input_Tensor->data.uint8, Input_Image_Data, DIGIT_WIDTH * DIGIT_HEIGHT);

    // // DEBUG: checksum of input pixels so we can tell if different digits
    // // actually carry different data into the model
    // {
    //     uint32_t sum = 0;
    //     for (int k = 0; k < DIGIT_WIDTH * DIGIT_HEIGHT; k++) sum += Input_Image_Data[k];
    //     ESP_LOGI(TAG_AI, "Input checksum = %lu (first px=%d)", (unsigned long)sum, Input_Image_Data[0]);
    // }

    // run inference(invoke)
    TfLiteStatus Status = Global_Interpreter->Invoke();
    if (Status != kTfLiteOk)
    {
        // ESP_LOGE(TAG_AI, "Invoke Failed!");
        return false;
    }

    // process output data
    uint8_t *Output_Data = Output_Tensor->data.uint8; // assuming output tensor is of type uint8_t
    int Class_Count = Output_Tensor->bytes;           // number of classes (size of output tensor)
    
    int Best_Class_Index = 0;
    uint8_t Max_Value = Output_Data[0];

    // find the class with the highest score (ArgMax)
    for (int i = 1; i < Class_Count; i++)
    {
        if (Output_Data[i] > Max_Value)
        {
            Max_Value = Output_Data[i];
            Best_Class_Index = i;
        }
    }

    // calculate probability -> dequantize the output value
    float Probability = (Max_Value - Output_Tensor->params.zero_point) * Output_Tensor->params.scale;

    *Output_Class = Best_Class_Index;  // predicted class
    *Output_Probability = Probability; // predicted probability

    return true;
}