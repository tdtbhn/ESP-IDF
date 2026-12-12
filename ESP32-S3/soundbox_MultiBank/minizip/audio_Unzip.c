#include "audio_Unzip.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include "freertos/task.h"
#include "unzip.h"

#define AUDIO_UNZIP_PATH_MAX        384U
#define AUDIO_UNZIP_ENTRY_MAX       255U
#define AUDIO_UNZIP_BUFFER_SIZE     4096U
#define AUDIO_UNZIP_IO_YIELD_COUNT  8U

typedef struct {
    TaskHandle_t caller;
    const char *branch_name;
} audio_unzip_multibank_test_args_t;



typedef struct {
    const char *zip_path;
    const char *output_dir;
} audio_unzip_job_t;

typedef struct {
    zlib_filefunc64_def base;
    uint32_t operation_count;
} audio_unzip_io_context_t;

static const char *TAG = "AUDIO_UNZIP";
static portMUX_TYPE s_state_lock = portMUX_INITIALIZER_UNLOCKED;
static bool s_unzip_busy;

static void audio_unzip_io_maybe_yield(audio_unzip_io_context_t *context)
{
    if (++context->operation_count >= AUDIO_UNZIP_IO_YIELD_COUNT) {
        context->operation_count = 0;
        vTaskDelay(1);
    }
}

static voidpf ZCALLBACK audio_unzip_io_open(voidpf opaque,
                                            const void *filename,
                                            int mode)
{
    audio_unzip_io_context_t *context = opaque;
    return context->base.zopen64_file(context->base.opaque, filename, mode);
}

static uLong ZCALLBACK audio_unzip_io_read(voidpf opaque,
                                           voidpf stream,
                                           void *buffer,
                                           uLong size)
{
    audio_unzip_io_context_t *context = opaque;
    uLong result = context->base.zread_file(context->base.opaque, stream, buffer, size);
    audio_unzip_io_maybe_yield(context);
    return result;
}

static uLong ZCALLBACK audio_unzip_io_write(voidpf opaque,
                                            voidpf stream,
                                            const void *buffer,
                                            uLong size)
{
    audio_unzip_io_context_t *context = opaque;
    uLong result = context->base.zwrite_file(context->base.opaque, stream, buffer, size);
    audio_unzip_io_maybe_yield(context);
    return result;
}

static ZPOS64_T ZCALLBACK audio_unzip_io_tell(voidpf opaque, voidpf stream)
{
    audio_unzip_io_context_t *context = opaque;
    return context->base.ztell64_file(context->base.opaque, stream);
}

static long ZCALLBACK audio_unzip_io_seek(voidpf opaque,
                                          voidpf stream,
                                          ZPOS64_T offset,
                                          int origin)
{
    audio_unzip_io_context_t *context = opaque;
    long result = context->base.zseek64_file(context->base.opaque, stream, offset, origin);
    audio_unzip_io_maybe_yield(context);
    return result;
}

static int ZCALLBACK audio_unzip_io_close(voidpf opaque, voidpf stream)
{
    audio_unzip_io_context_t *context = opaque;
    return context->base.zclose_file(context->base.opaque, stream);
}

static int ZCALLBACK audio_unzip_io_error(voidpf opaque, voidpf stream)
{
    audio_unzip_io_context_t *context = opaque;
    return context->base.zerror_file(context->base.opaque, stream);
}

static void audio_unzip_init_cooperative_io(audio_unzip_io_context_t *context,
                                            zlib_filefunc64_def *file_functions)
{
    memset(context, 0, sizeof(*context));
    fill_fopen64_filefunc(&context->base);

    memset(file_functions, 0, sizeof(*file_functions));
    file_functions->zopen64_file = audio_unzip_io_open;
    file_functions->zread_file = audio_unzip_io_read;
    file_functions->zwrite_file = audio_unzip_io_write;
    file_functions->ztell64_file = audio_unzip_io_tell;
    file_functions->zseek64_file = audio_unzip_io_seek;
    file_functions->zclose_file = audio_unzip_io_close;
    file_functions->zerror_file = audio_unzip_io_error;
    file_functions->opaque = context;
}

/* ZIP con cua goi tong general + default duoc dat truc tiep trong /spiffs. */
static const audio_unzip_job_t s_combined_general_jobs[] = {
    { AUDIO_UNZIP_ROOT_PATH "/voice_north_general.zip", AUDIO_UNZIP_NORTH_GENERAL_PATH },
    { AUDIO_UNZIP_ROOT_PATH "/voice_central_general.zip", AUDIO_UNZIP_CENTRAL_GENERAL_PATH },
    { AUDIO_UNZIP_ROOT_PATH "/voice_south_general.zip", AUDIO_UNZIP_SOUTH_GENERAL_PATH },
};

static const audio_unzip_job_t s_combined_default_jobs[] = {
    { AUDIO_UNZIP_ROOT_PATH "/voice_north_default.zip", AUDIO_UNZIP_NORTH_DEFAULT_PATH },
    { AUDIO_UNZIP_ROOT_PATH "/voice_central_default.zip", AUDIO_UNZIP_CENTRAL_DEFAULT_PATH },
    { AUDIO_UNZIP_ROOT_PATH "/voice_south_default.zip", AUDIO_UNZIP_SOUTH_DEFAULT_PATH },
};

/* ZIP con cua tung goi OTA rieng duoc giai nen vao thu muc tam rieng. */
static const audio_unzip_job_t s_general_jobs[] = {
    { AUDIO_UNZIP_GENERAL_PATH "/voice_north_general.zip", AUDIO_UNZIP_NORTH_GENERAL_PATH },
    { AUDIO_UNZIP_GENERAL_PATH "/voice_central_general.zip", AUDIO_UNZIP_CENTRAL_GENERAL_PATH },
    { AUDIO_UNZIP_GENERAL_PATH "/voice_south_general.zip", AUDIO_UNZIP_SOUTH_GENERAL_PATH },
};

static const audio_unzip_job_t s_default_jobs[] = {
    { AUDIO_UNZIP_DEFAULT_PATH "/voice_north_default.zip", AUDIO_UNZIP_NORTH_DEFAULT_PATH },
    { AUDIO_UNZIP_DEFAULT_PATH "/voice_central_default.zip", AUDIO_UNZIP_CENTRAL_DEFAULT_PATH },
    { AUDIO_UNZIP_DEFAULT_PATH "/voice_south_default.zip", AUDIO_UNZIP_SOUTH_DEFAULT_PATH },
};

static const audio_unzip_job_t s_multibank_jobs[] = {
    { AUDIO_UNZIP_MULTIBANK_PATH "/voice_north_multibank.zip",
      AUDIO_UNZIP_NORTH_MULTIBANK_PATH },
    { AUDIO_UNZIP_MULTIBANK_PATH "/voice_central_multibank.zip",
      AUDIO_UNZIP_CENTRAL_MULTIBANK_PATH },
    { AUDIO_UNZIP_MULTIBANK_PATH "/voice_south_multibank.zip",
      AUDIO_UNZIP_SOUTH_MULTIBANK_PATH },
};

static bool audio_unzip_claim(void)
{
    bool claimed = false;

    portENTER_CRITICAL(&s_state_lock);
    if (!s_unzip_busy) {
        s_unzip_busy = true;
        claimed = true;
    }
    portEXIT_CRITICAL(&s_state_lock);

    return claimed;
}

static void audio_unzip_release(void)
{
    portENTER_CRITICAL(&s_state_lock);
    s_unzip_busy = false;
    portEXIT_CRITICAL(&s_state_lock);
}

static bool audio_unzip_file_exists(const char *path)
{
    struct stat info;
    return path != NULL && stat(path, &info) == 0 && S_ISREG(info.st_mode) && info.st_size > 0;
}

static bool audio_unzip_is_spiffs_path(const char *path)
{
    const size_t root_length = strlen(AUDIO_UNZIP_ROOT_PATH);

    return path != NULL &&
           strncmp(path, AUDIO_UNZIP_ROOT_PATH, root_length) == 0 &&
           (path[root_length] == '\0' || path[root_length] == '/');
}

static esp_err_t audio_unzip_make_dir(const char *path)
{
    struct stat info;

    if (mkdir(path, 0775) == 0 || errno == EEXIST) {
        return ESP_OK;
    }
    if (stat(path, &info) == 0 && S_ISDIR(info.st_mode)) {
        return ESP_OK;
    }

    /* SPIFFS la filesystem phang, cac "thu muc" chi la mot phan ten file. */
    if (audio_unzip_is_spiffs_path(path)) {
        return ESP_OK;
    }

    ESP_LOGE(TAG, "Cannot create directory %s (errno=%d)", path, errno);
    return ESP_FAIL;
}

static esp_err_t audio_unzip_make_dirs(char *path)
{
    size_t length;

    if (path == NULL || path[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    length = strlen(path);
    for (size_t i = 1; i < length; ++i) {
        if (path[i] != '/') {
            continue;
        }

        path[i] = '\0';
        if (path[0] != '\0' && audio_unzip_make_dir(path) != ESP_OK) {
            path[i] = '/';
            return ESP_FAIL;
        }
        path[i] = '/';
    }

    return audio_unzip_make_dir(path);
}

static esp_err_t audio_unzip_make_parent_dirs(char *file_path)
{
    char *last_slash = strrchr(file_path, '/');

    if (last_slash == NULL || last_slash == file_path) {
        return ESP_OK;
    }

    *last_slash = '\0';
    esp_err_t ret = audio_unzip_make_dirs(file_path);
    *last_slash = '/';
    return ret;
}

static esp_err_t audio_unzip_normalize_entry(const char *entry,
                                             char *normalized,
                                             size_t normalized_size,
                                             bool *is_directory)
{
    size_t input_index = 0;
    size_t output_index = 0;

    if (entry == NULL || entry[0] == '\0' || normalized == NULL ||
        normalized_size == 0 || is_directory == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    *is_directory = false;
    if (entry[0] == '/' || entry[0] == '\\') {
        return ESP_ERR_INVALID_ARG;
    }

    while (entry[input_index] != '\0') {
        size_t component_start;
        size_t component_length;

        while (entry[input_index] == '/' || entry[input_index] == '\\') {
            ++input_index;
        }
        if (entry[input_index] == '\0') {
            *is_directory = true;
            break;
        }

        component_start = input_index;
        while (entry[input_index] != '\0' &&
               entry[input_index] != '/' && entry[input_index] != '\\') {
            ++input_index;
        }
        component_length = input_index - component_start;

        if (component_length == 1 && entry[component_start] == '.') {
            continue;
        }
        if (component_length == 2 && entry[component_start] == '.' &&
            entry[component_start + 1] == '.') {
            return ESP_ERR_INVALID_ARG;
        }
        if (memchr(entry + component_start, ':', component_length) != NULL) {
            return ESP_ERR_INVALID_ARG;
        }

        if (output_index != 0) {
            if (output_index + 1 >= normalized_size) {
                return ESP_ERR_INVALID_SIZE;
            }
            normalized[output_index++] = '/';
        }
        if (component_length == 0 || output_index + component_length >= normalized_size) {
            return ESP_ERR_INVALID_SIZE;
        }

        memcpy(normalized + output_index, entry + component_start, component_length);
        output_index += component_length;
    }

    if (output_index == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    normalized[output_index] = '\0';
    return ESP_OK;
}

static esp_err_t audio_unzip_extract_current_file(unzFile archive,
                                                  const char *output_dir,
                                                  const char *entry_name,
                                                  uint8_t *buffer)
{
    char normalized[AUDIO_UNZIP_ENTRY_MAX + 1];
    char output_path[AUDIO_UNZIP_PATH_MAX];
    bool is_directory = false;
    esp_err_t ret = audio_unzip_normalize_entry(entry_name, normalized,
                                                sizeof(normalized), &is_directory);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Unsafe or invalid ZIP entry: %s", entry_name);
        return ret;
    }

    int length = snprintf(output_path, sizeof(output_path), "%s/%s", output_dir, normalized);
    if (length < 0 || (size_t)length >= sizeof(output_path)) {
        return ESP_ERR_INVALID_SIZE;
    }

    if (is_directory) {
        return audio_unzip_make_dirs(output_path);
    }
    ret = audio_unzip_make_parent_dirs(output_path);
    if (ret != ESP_OK) {
        return ret;
    }

    int unzip_ret = unzOpenCurrentFile(archive);
    if (unzip_ret != UNZ_OK) {
        ESP_LOGE(TAG, "Cannot open ZIP entry %s (minizip=%d)", entry_name, unzip_ret);
        return ESP_FAIL;
    }

    FILE *output_file = fopen(output_path, "wb");
    if (output_file == NULL) {
        ESP_LOGE(TAG, "Cannot create %s (errno=%d)", output_path, errno);
        (void)unzCloseCurrentFile(archive);
        return ESP_FAIL;
    }

    while (true) {
        unzip_ret = unzReadCurrentFile(archive, buffer, AUDIO_UNZIP_BUFFER_SIZE);
        if (unzip_ret < 0) {
            ESP_LOGE(TAG, "Cannot read ZIP entry %s (minizip=%d)", entry_name, unzip_ret);
            ret = ESP_FAIL;
            break;
        }
        if (unzip_ret == 0) {
            break;
        }
        if (fwrite(buffer, 1, (size_t)unzip_ret, output_file) != (size_t)unzip_ret) {
            ESP_LOGE(TAG, "Cannot write %s (errno=%d)", output_path, errno);
            ret = ESP_FAIL;
            break;
        }
    }

    if (fclose(output_file) != 0) {
        ret = ESP_FAIL;
    }
    unzip_ret = unzCloseCurrentFile(archive);
    if (unzip_ret != UNZ_OK) {
        ESP_LOGE(TAG, "CRC/close error for %s (minizip=%d)", entry_name, unzip_ret);
        ret = ESP_FAIL;
    }
    if (ret != ESP_OK) {
        (void)unlink(output_path);
    }

    return ret;
}

static esp_err_t audio_unzip_extract(const char *zip_file_path, const char *output_dir)
{
    esp_err_t ret = ESP_OK;
    unzFile archive = NULL;
    uint8_t *buffer = NULL;
    audio_unzip_io_context_t io_context;
    zlib_filefunc64_def file_functions;

    if (zip_file_path == NULL || zip_file_path[0] == '\0' ||
        output_dir == NULL || output_dir[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    if (!audio_unzip_file_exists(zip_file_path)) {
        ESP_LOGE(TAG, "ZIP does not exist or is empty: %s", zip_file_path);
        return ESP_ERR_NOT_FOUND;
    }

    char output_dir_copy[AUDIO_UNZIP_PATH_MAX];
    int output_length = snprintf(output_dir_copy, sizeof(output_dir_copy), "%s", output_dir);
    if (output_length < 0 || (size_t)output_length >= sizeof(output_dir_copy)) {
        return ESP_ERR_INVALID_SIZE;
    }
    ret = audio_unzip_make_dirs(output_dir_copy);
    if (ret != ESP_OK) {
        return ret;
    }

    audio_unzip_init_cooperative_io(&io_context, &file_functions);
    archive = unzOpen2_64(zip_file_path, &file_functions);
    if (archive == NULL) {
        ESP_LOGE(TAG, "Cannot open ZIP: %s", zip_file_path);
        return ESP_FAIL;
    }

    buffer = malloc(AUDIO_UNZIP_BUFFER_SIZE);
    if (buffer == NULL) {
        unzClose(archive);
        return ESP_ERR_NO_MEM;
    }

    int unzip_ret = unzGoToFirstFile(archive);
    if (unzip_ret != UNZ_OK) {
        ESP_LOGE(TAG, "ZIP has no readable first entry: %s (minizip=%d)",
                 zip_file_path, unzip_ret);
        ret = ESP_FAIL;
        goto cleanup;
    }

    do {
        unz_file_info file_info = {0};
        char entry_name[AUDIO_UNZIP_ENTRY_MAX + 1] = {0};

        unzip_ret = unzGetCurrentFileInfo(archive, &file_info, entry_name,
                                          sizeof(entry_name), NULL, 0, NULL, 0);
        if (unzip_ret != UNZ_OK || file_info.size_filename > AUDIO_UNZIP_ENTRY_MAX) {
            ESP_LOGE(TAG, "Cannot read ZIP entry name (minizip=%d, length=%lu)",
                     unzip_ret, (unsigned long)file_info.size_filename);
            ret = (file_info.size_filename > AUDIO_UNZIP_ENTRY_MAX) ?
                      ESP_ERR_INVALID_SIZE : ESP_FAIL;
            break;
        }

        ret = audio_unzip_extract_current_file(archive, output_dir, entry_name, buffer);
        if (ret != ESP_OK) {
            break;
        }

        unzip_ret = unzGoToNextFile(archive);
    } while (unzip_ret == UNZ_OK);

    if (ret == ESP_OK && unzip_ret != UNZ_END_OF_LIST_OF_FILE) {
        ESP_LOGE(TAG, "Cannot advance ZIP %s (minizip=%d)", zip_file_path, unzip_ret);
        ret = ESP_FAIL;
    }

cleanup:
    free(buffer);
    if (unzClose(archive) != UNZ_OK && ret == ESP_OK) {
        ret = ESP_FAIL;
    }

    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "Extracted %s -> %s", zip_file_path, output_dir);
    }
    return ret;
}

static void audio_unzip_remember_first_error(esp_err_t *result, esp_err_t current)
{
    if (*result == ESP_OK && current != ESP_OK) {
        *result = current;
    }
}

static esp_err_t audio_unzip_run_jobs(const audio_unzip_job_t *jobs, size_t job_count)
{
    esp_err_t result = ESP_OK;

    for (size_t i = 0; i < job_count; ++i) {
        esp_err_t ret = audio_unzip_extract(jobs[i].zip_path, jobs[i].output_dir);
        audio_unzip_remember_first_error(&result, ret);

        if (unlink(jobs[i].zip_path) != 0 && errno != ENOENT) {
            ESP_LOGW(TAG, "Cannot delete processed ZIP %s (errno=%d)",
                     jobs[i].zip_path, errno);
            audio_unzip_remember_first_error(&result, ESP_FAIL);
        }
    }

    return result;
}

static esp_err_t audio_unzip_stage_outer_archive(const char *zip_file_path,
                                                 char *staged_path,
                                                 size_t staged_path_size)
{
    const char *last_slash = strrchr(zip_file_path, '/');
    size_t directory_length = last_slash != NULL ? (size_t)(last_slash - zip_file_path) : 0;

    if (directory_length == 0) {
        int length = snprintf(staged_path, staged_path_size, ".audio_unzip_outer.tmp");
        if (length < 0 || (size_t)length >= staged_path_size) {
            return ESP_ERR_INVALID_SIZE;
        }
    } else {
        int length = snprintf(staged_path, staged_path_size, "%.*s/.audio_unzip_outer.tmp",
                              (int)directory_length, zip_file_path);
        if (length < 0 || (size_t)length >= staged_path_size) {
            return ESP_ERR_INVALID_SIZE;
        }
    }

    if (strcmp(staged_path, zip_file_path) == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (unlink(staged_path) != 0 && errno != ENOENT) {
        ESP_LOGE(TAG, "Cannot remove stale staging file %s (errno=%d)", staged_path, errno);
        return ESP_FAIL;
    }
    if (rename(zip_file_path, staged_path) != 0) {
        ESP_LOGE(TAG, "Cannot stage outer ZIP %s (errno=%d)", zip_file_path, errno);
        return ESP_FAIL;
    }

    return ESP_OK;
}

static esp_err_t audio_unzip_extract_outer(const char *zip_file_path, const char *output_dir)
{
    char staged_path[AUDIO_UNZIP_PATH_MAX];
    esp_err_t ret = audio_unzip_stage_outer_archive(zip_file_path, staged_path,
                                                    sizeof(staged_path));
    if (ret != ESP_OK) {
        return ret;
    }

    ret = audio_unzip_extract(staged_path, output_dir);
    if (unlink(staged_path) != 0 && errno != ENOENT) {
        ESP_LOGW(TAG, "Cannot delete staged ZIP %s (errno=%d)", staged_path, errno);
        if (ret == ESP_OK) {
            ret = ESP_FAIL;
        }
    }
    return ret;
}

static bool audio_unzip_valid_branch_name(const char *branch_name)
{
    size_t length;

    if (branch_name == NULL || branch_name[0] == '\0') {
        return false;
    }

    length = strlen(branch_name);
    if (length > 31) {
        return false;
    }
    for (size_t i = 0; i < length; ++i) {
        unsigned char value = (unsigned char)branch_name[i];
        if (!isalnum(value) && value != '_' && value != '-') {
            return false;
        }
    }

    return true;
}

static bool audio_unzip_is_dot_entry(const char *name)
{
    return name != NULL &&
           (strcmp(name, ".") == 0 || strcmp(name, "..") == 0);
}

static esp_err_t audio_unzip_delete_recursive(const char *path)
{
    struct stat info;

    /* SPIFFS phang: stat() tren "thu muc" tra ENOENT du van con file mang
     * prefix do -> phai liet ke bang opendir() truoc khi ket luan. */
    if (stat(path, &info) == 0 && !S_ISDIR(info.st_mode)) {
        return (unlink(path) == 0 || errno == ENOENT) ? ESP_OK : ESP_FAIL;
    }

    esp_err_t result = ESP_OK;
    bool made_progress = true;

    /* unlink trong luc readdir co the lam iterator bo sot entry -> quet
     * nhieu luot den khi khong xoa them duoc gi. */
    for (int pass = 0; made_progress && pass < 8; ++pass) {
        made_progress = false;
        DIR *directory = opendir(path);
        if (directory == NULL) {
            return errno == ENOENT ? result : ESP_FAIL;
        }
        struct dirent *entry;
        while ((entry = readdir(directory)) != NULL) {
            char child_path[AUDIO_UNZIP_PATH_MAX];
            if (audio_unzip_is_dot_entry(entry->d_name)) continue;
            int length = snprintf(child_path, sizeof(child_path), "%s/%s",
                                  path, entry->d_name);
            if (length < 0 || (size_t)length >= sizeof(child_path)) {
                audio_unzip_remember_first_error(&result, ESP_ERR_INVALID_SIZE);
                continue;
            }
            if (unlink(child_path) == 0) {
                made_progress = true;
            } else if (errno != ENOENT) {
                esp_err_t ret = audio_unzip_delete_recursive(child_path); /* thu muc that (FAT) */
                if (ret == ESP_OK) made_progress = true;
                audio_unzip_remember_first_error(&result, ret);
            }
        }
        if (closedir(directory) != 0) {
            audio_unzip_remember_first_error(&result, ESP_FAIL);
        }
    }

    if (rmdir(path) != 0 && errno != ENOENT && !audio_unzip_is_spiffs_path(path)) {
        audio_unzip_remember_first_error(&result, ESP_FAIL);
    }
    return result;
}

esp_err_t Audio_UnzipArchive(const char *zip_file_path, const char *output_dir)
{
    if (!audio_unzip_claim()) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t ret = audio_unzip_extract(zip_file_path, output_dir);
    audio_unzip_release();
    return ret;
}

static esp_err_t audio_unzip_voice_package(const char *zip_file_path,
                                            const char *staging_dir,
                                            const audio_unzip_job_t *jobs,
                                            size_t job_count)
{
    esp_err_t result;

    if (zip_file_path == NULL || zip_file_path[0] == '\0' ||
        staging_dir == NULL || jobs == NULL || job_count == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!audio_unzip_claim()) {
        return ESP_ERR_INVALID_STATE;
    }

    result = audio_unzip_extract_outer(zip_file_path, staging_dir);
    if (result == ESP_OK) {
        result = audio_unzip_run_jobs(jobs, job_count);
    }

    audio_unzip_release();
    return result;
}

esp_err_t Audio_UnzipVoiceGeneral(const char *zip_file_path)
{
    return audio_unzip_voice_package(
        zip_file_path,
        AUDIO_UNZIP_GENERAL_PATH,
        s_general_jobs,
        sizeof(s_general_jobs) / sizeof(s_general_jobs[0]));
}

esp_err_t Audio_UnzipVoiceDefault(const char *zip_file_path)
{
    return audio_unzip_voice_package(
        zip_file_path,
        AUDIO_UNZIP_DEFAULT_PATH,
        s_default_jobs,
        sizeof(s_default_jobs) / sizeof(s_default_jobs[0]));
}

esp_err_t Audio_UnzipVoice3Region(void)
{
    esp_err_t result;

    if (!audio_unzip_claim()) {
        return ESP_ERR_INVALID_STATE;
    }

    result = audio_unzip_extract_outer(AUDIO_UNZIP_3REGION_ZIP_PATH,
                                       AUDIO_UNZIP_ROOT_PATH);
    if (result == ESP_OK) {
        result = audio_unzip_run_jobs(
            s_combined_general_jobs,
            sizeof(s_combined_general_jobs) / sizeof(s_combined_general_jobs[0]));

        esp_err_t default_result = audio_unzip_run_jobs(
            s_combined_default_jobs,
            sizeof(s_combined_default_jobs) / sizeof(s_combined_default_jobs[0]));
        audio_unzip_remember_first_error(&result, default_result);
    }

    audio_unzip_release();
    return result;
}

esp_err_t Audio_UnzipVoiceMultibank(const char *branch_name)
{
    char zip_file_path[AUDIO_UNZIP_PATH_MAX];

    if (!audio_unzip_valid_branch_name(branch_name)) {
        ESP_LOGE(TAG, "Invalid branch name");
        return ESP_ERR_INVALID_ARG;
    }

    int length = snprintf(zip_file_path, sizeof(zip_file_path),
                          AUDIO_UNZIP_ROOT_PATH "/voice_%s.zip", branch_name);
    if (length < 0 || (size_t)length >= sizeof(zip_file_path)) {
        return ESP_ERR_INVALID_SIZE;
    }

    if (!audio_unzip_claim()) {
        return ESP_ERR_INVALID_STATE;
    }

    ESP_LOGI(TAG, "Unzip multibank branch %s: %s -> %s",
             branch_name, zip_file_path, AUDIO_UNZIP_MULTIBANK_PATH);

    esp_err_t result = audio_unzip_extract(zip_file_path,
                                           AUDIO_UNZIP_MULTIBANK_PATH);
    if (result == ESP_OK) {
        result = audio_unzip_run_jobs(
            s_multibank_jobs,
            sizeof(s_multibank_jobs) / sizeof(s_multibank_jobs[0]));
    }
    if (result == ESP_OK && unlink(zip_file_path) != 0 && errno != ENOENT) {
        ESP_LOGE(TAG, "Cannot delete processed ZIP %s (errno=%d)",
                 zip_file_path, errno);
        result = ESP_FAIL;
    }

    audio_unzip_release();
    return result;
}

int Audio_IsUnzipBusy(void)
{
    bool busy;

    portENTER_CRITICAL(&s_state_lock);
    busy = s_unzip_busy;
    portEXIT_CRITICAL(&s_state_lock);
    return busy ? 1 : 0;
}

esp_err_t Audio_DeleteVoiceMultibankFiles(void)
{
    static const char *const paths[] = {
        AUDIO_UNZIP_MULTIBANK_PATH,
        AUDIO_UNZIP_NORTH_MULTIBANK_PATH,
        AUDIO_UNZIP_CENTRAL_MULTIBANK_PATH,
        AUDIO_UNZIP_SOUTH_MULTIBANK_PATH,
    };

    if (!audio_unzip_claim()) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t ret = ESP_OK;
    for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); ++i) {
        esp_err_t current = audio_unzip_delete_recursive(paths[i]);
        audio_unzip_remember_first_error(&ret, current);
    }
    audio_unzip_release();

    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "Deleted all multibank voice directories");
    } else {
        ESP_LOGE(TAG, "Cannot completely delete multibank voice directories");
    }
    return ret;
}


/*============================== DAV Test Audio ==================================================================*/
// The unzip call chain (minizip inflate + several path buffers + SPIFFS/VFS)
// needs far more stack than the main task's CONFIG_ESP_MAIN_TASK_STACK_SIZE
// (3584 bytes), so run it on a dedicated worker task with a large stack.
#define AUDIO_UNZIP_TEST_TASK_STACK   8192
#define AUDIO_UNZIP_TEST_TASK_PRIO    5

static void audio_unzip_startup_test_task(void *arg) // DAV unzip Audio 3 miền
{
    TaskHandle_t caller = (TaskHandle_t)arg;

    esp_err_t ret = Audio_UnzipVoice3Region();
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "Voice 3 region extracted successfully");
    } else {
        ESP_LOGE(TAG, "Unzip voice 3 region failed: %s (0x%x)",
                 esp_err_to_name(ret), (unsigned int)ret);
    }

    xTaskNotifyGive(caller);
    vTaskDelete(NULL);
}

void audio_unzip_startup(void) // DAV unzip Audio 3 miền
{
    struct stat file_info;

    if (stat(AUDIO_UNZIP_3REGION_ZIP_PATH, &file_info) != 0 ||
        !S_ISREG(file_info.st_mode) || file_info.st_size <= 0) {
        ESP_LOGW(TAG, "Unzip test skipped, ZIP not found: %s",
                 AUDIO_UNZIP_3REGION_ZIP_PATH);
        return;
    }

    ESP_LOGI(TAG, "Unzip test started: %s (%ld bytes)",AUDIO_UNZIP_3REGION_ZIP_PATH, (long)file_info.st_size);

    BaseType_t created = xTaskCreate(audio_unzip_startup_test_task,
                                     "unzip_test",
                                     AUDIO_UNZIP_TEST_TASK_STACK,
                                     xTaskGetCurrentTaskHandle(),
                                     AUDIO_UNZIP_TEST_TASK_PRIO,
                                     NULL);
    if (created != pdPASS) {
        ESP_LOGE(TAG, "Cannot create unzip test task (out of memory)");
        return;
    }

    // Wait for the worker task to finish so extraction completes before boot.
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
}


void audio_unzip_multibank_task(void *arg)
{
    const audio_unzip_multibank_test_args_t *args =
        (const audio_unzip_multibank_test_args_t *)arg;

    esp_err_t ret = Audio_UnzipVoiceMultibank(args->branch_name);
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "Voice multibank %s extracted successfully", args->branch_name);
    } else {
        ESP_LOGE(TAG, "Unzip voice multibank %s failed: %s (0x%x)",  args->branch_name, esp_err_to_name(ret), (unsigned int)ret);
    }

    xTaskNotifyGive(args->caller);
    vTaskDelete(NULL);
}

void audio_unzip_multibank(const char *branch_name)
{
    if (branch_name == NULL || branch_name[0] == '\0') {
        ESP_LOGE(TAG, "Multibank unzip test skipped: branch name is empty");
        return;
    }

    audio_unzip_multibank_test_args_t args = {
        .caller = xTaskGetCurrentTaskHandle(),
        .branch_name = branch_name,
    };

    BaseType_t created = xTaskCreate(audio_unzip_multibank_task,
                                     "unzip_bank",
                                     AUDIO_UNZIP_TEST_TASK_STACK,
                                     &args,
                                     AUDIO_UNZIP_TEST_TASK_PRIO,
                                     NULL);
    if (created != pdPASS) {
        ESP_LOGE(TAG, "Cannot create multibank unzip task (out of memory)");
        return;
    }

    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
}
