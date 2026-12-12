#include <stdio.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <driver/gpio.h>

/*
tuần tự
    code này là ví dụ về việc tạo và chạy hai task song song trong FreeRTOS trên ESP32.
    Mỗi task sẽ in ra một thông báo và sau đó tạm dừng trong một khoảng thời gian nhất định.
*/

/*
    ý nghĩa của tham số void *pvParameters trong hàm task là để truyền dữ liệu vào task khi nó được khởi tạo.
    có thể sử dụng tham số này để truyền bất kỳ dữ liệu nào cần thiết cho task đó.
    ví dụ có thể truyền int , struct .....

    1. truyền int
    void myTask(void *pvParameters) void : vô định -> ép kiểu nó về int char float struct enum ...
    {
        int task_id = (int)pvParameters;
        while (1) {
            printf("Task ID: %d\n", task_id);
            vTaskDelay(1000 / portTICK_PERIOD_MS);
    }

    2. truyền struct
    typedef struct {
    int id;
    char name[16];
    } TaskInfo;

    void myTask(void *pvParameters)
    {
        TaskInfo *info = (TaskInfo *)pvParameters;
        while (1) {
            printf("Task %d: %s\n", info->id, info->name);
            vTaskDelay(1000 / portTICK_PERIOD_MS);
        }
    }

     for(;;) ~ while(1)

    trong các task phải có while(1) để có thể chạy liên tục , có một số trường hợp
    có thể không cần thiết while(1) nếu task chỉ cần chạy 1 lần và sau đó kết thúc,
    nếu không có hàm while(1) thì phải gọi hàm vTaskDelete(NULL) để xóa task sau khi hoàn thành công việc của nó,
    nếu không thì khi thoát khỏi hàm sẽ đi vào vùng không xác định gây lỗi hệ thống
    RTOS không cho phép kết thúc 1 task như gọi return nên phải có hàm vTaskDelete(NULL) để xóa task.
    ví dụ
    void task_one_shot(void *pvParameters)
    {
        do_some_work();
        vTaskDelete(NULL);  // Xóa chính task này sau khi chạy xong
    }
*/

typedef struct
{
    int id;
    char name[16];
} TaskInfo;

void task_1(void *pvParameters)
{
    int task_id = (int)pvParameters; // Lấy ID của task từ tham số
    while (1)
    {

        printf("Task ID: %d is running\n", task_id);
        vTaskDelay(1000 / portTICK_PERIOD_MS); // Delay for 10 milliseconds
    }
}

void task_2(void *pvParameters)
{
    int task_id = (int)pvParameters; // Lấy ID của task từ tham số

    while (1)
    {
        printf("Task ID: %d is running\n", task_id);
        vTaskDelay(1000 / portTICK_PERIOD_MS); // Delay for 20 milliseconds
    }
}

void task_3(void *pvParameters)
{
    TaskInfo *info = (TaskInfo *)pvParameters;
    while (1)
    {
        printf("Task %d: %s\n", info->id, info->name);
        vTaskDelay(1000 / portTICK_PERIOD_MS);
    }
}

void task_on_shot(void *pvParameters)
{
    printf("One-shot task is running\n");
    vTaskDelete(NULL);
}

void app_main(void)
{
    /*
    BaseType_t xTaskCreate(
    TaskFunction_t pvTaskCode,
    const char * const pcName,
    configSTACK_DEPTH_TYPE usStackDepth,
    void *pvParameters,
    UBaseType_t uxPriority,
    TaskHandle_t *pxCreatedTask
    );
    trong đó:
        pvTaskCode	    Con trỏ đến hàm thực thi của task. Ví dụ: task_1, task_2. Hàm này phải có định dạng: void task(void *pvParameters).
        pcName	        Tên task, chủ yếu để hiển thị trong công cụ debug hoặc log.
        usStackDepth	Kích thước của ngăn xếp (stack) cấp phát cho task. Đơn vị là word (với ESP32, 1 word = 4 bytes). Ví dụ: 2048 words = 8KB stack.
        pvParameters	Dữ liệu bạn muốn truyền vào task khi khởi tạo. Nếu không có gì cần truyền, dùng NULL.
        uxPriority	    Độ ưu tiên của task. FreeRTOS cho phép task có nhiều mức độ ưu tiên. Task có độ ưu tiên cao hơn sẽ được scheduler chọn chạy trước.
        pxCreatedTask	Con trỏ đến TaskHandle_t, giúp bạn quản lý task về sau (xóa, tạm dừng, đổi độ ưu tiên,...). Nếu bạn không cần, truyền vào NULL.

    */
    xTaskCreate(task_1,   // con trỏ đến hàm thực thi của task
                "Task 1", // tên task
                2048,     // kích thước ngăn xếp (stack size) cho task, 2048 words = 8KB
                (int)1,   // không có tham số nào cần truyền vào task, nên dùng NULL
                1,        // độ ưu tiên của task, 1 là mức ưu tiên thấp
                NULL);    // không cần quản lý task này sau khi tạo, nên truyền NULL

    xTaskCreate(task_2, "Task 2", 2048, (int)2, 1, NULL);

    static TaskInfo task_info = {3, "Task 3"};
    xTaskCreate(task_3, "Task 3", 2048, &task_info, 2, NULL);

    xTaskCreate(task_on_shot, "One Shot Task", 2048, NULL, 3, NULL);
}
