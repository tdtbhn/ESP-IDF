/*
 * voice_update.c
 *
 * Cap nhat le tung file voice tu goi /spiffs/voice_VNPT.zip (zip long nhau).
 * Xem mo ta luong va rule duong dan trong voice_update.h
 *
 * Ban chay tren ESP-IDF: thao tac file dung POSIX (stdio/dirent/stat), giai nen
 * dung Audio_UnzipArchive() cua module minizip, va lay fs_guard cua project khi
 * thay file de khong dap vao file ma player dang doc.
 */
#include "voice_update.h"

#include <dirent.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "cJSON.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include "freertos/task.h"

#include "audio_Unzip.h"
#include "fs_guard.h"

static const char *TAG = "VOICE_UPDATE";

/* ------------------------------------------------------------------------- */
/* Bang anh xa ten thu muc trong goi -> thu muc voice tren thiet bi.          */
/* Vua la rule sinh duong dan dich, vua la danh sach de do tim thu muc khi     */
/* goi khong dung zip con.                                                    */
/*                                                                            */
/* Dich lay dung layout ma Audio_ParseMP3Path() doc: /spiffs/<mien>_general,   */
/* /spiffs/<mien>_default va /spiffs/voice_multibank/voice_multibank_<mien>.   */
/* Nhom ten "voice_*" la ten cac thu muc/ZIP con cua goi OTA voice hien co,    */
/* nhan luon de dung lai duoc goi da dong san.                                */
/* ------------------------------------------------------------------------- */
typedef struct
{
    const char *folderName;
    const char *dstDir;
} VoiceFolderMap_t;

static const VoiceFolderMap_t g_folderMap[] = {
    {"north_general",         AUDIO_UNZIP_NORTH_GENERAL_PATH},
    {"central_general",       AUDIO_UNZIP_CENTRAL_GENERAL_PATH},
    {"south_general",         AUDIO_UNZIP_SOUTH_GENERAL_PATH},
    {"north_default",         AUDIO_UNZIP_NORTH_DEFAULT_PATH},
    {"central_default",       AUDIO_UNZIP_CENTRAL_DEFAULT_PATH},
    {"south_default",         AUDIO_UNZIP_SOUTH_DEFAULT_PATH},
    {"north_multibank",       AUDIO_UNZIP_NORTH_MULTIBANK_PATH},
    {"central_multibank",     AUDIO_UNZIP_CENTRAL_MULTIBANK_PATH},
    {"south_multibank",       AUDIO_UNZIP_SOUTH_MULTIBANK_PATH},

    {"voice_north_general",   AUDIO_UNZIP_NORTH_GENERAL_PATH},
    {"voice_central_general", AUDIO_UNZIP_CENTRAL_GENERAL_PATH},
    {"voice_south_general",   AUDIO_UNZIP_SOUTH_GENERAL_PATH},
    {"voice_north_default",   AUDIO_UNZIP_NORTH_DEFAULT_PATH},
    {"voice_central_default", AUDIO_UNZIP_CENTRAL_DEFAULT_PATH},
    {"voice_south_default",   AUDIO_UNZIP_SOUTH_DEFAULT_PATH},
    {"voice_multibank_north",   AUDIO_UNZIP_NORTH_MULTIBANK_PATH},
    {"voice_multibank_central", AUDIO_UNZIP_CENTRAL_MULTIBANK_PATH},
    {"voice_multibank_south",   AUDIO_UNZIP_SOUTH_MULTIBANK_PATH},
};

#define VOICE_FOLDER_MAP_COUNT (sizeof(g_folderMap) / sizeof(g_folderMap[0]))

/* Chi cho phep ghi vao cac goc thu muc voice. Chan typo kieu /spiffs/config/... */
static const char *const g_allowedPrefix[] = {
    AUDIO_UNZIP_NORTH_GENERAL_PATH   "/",
    AUDIO_UNZIP_CENTRAL_GENERAL_PATH "/",
    AUDIO_UNZIP_SOUTH_GENERAL_PATH   "/",
    AUDIO_UNZIP_NORTH_DEFAULT_PATH   "/",
    AUDIO_UNZIP_CENTRAL_DEFAULT_PATH "/",
    AUDIO_UNZIP_SOUTH_DEFAULT_PATH   "/",
    AUDIO_UNZIP_MULTIBANK_PATH       "/",
};

/* ------------------------------------------------------------------------- */
/* Bo dem. Cap phat mot lan tren heap khi chay (~16KB) roi tra lai ngay, chu   */
/* khong de o .bss: ESP32-S3 khong co PSRAM, giu chung ay RAM ca doi may cho   */
/* mot viec chi lam luc boot thi qua phi.                                     */
/* ------------------------------------------------------------------------- */
typedef struct
{
    char name[VOICE_UPDATE_NAME_LEN];
    int  isDir;
} VoiceScanEntry_t;

typedef struct
{
    VoiceScanEntry_t scanList[VOICE_UPDATE_MAX_ENTRIES];
    int              scanCount;

    /* Ban sao ket qua quet cho vong lap file (scanList bi ghi de o moi lan quet) */
    char fileNames[VOICE_UPDATE_MAX_ENTRIES][VOICE_UPDATE_NAME_LEN];
    int  fileIsDir[VOICE_UPDATE_MAX_ENTRIES];

    /* Ban sao danh sach zip con, tach theo do sau vi ham giai nen goi de quy */
    char zipNames[VOICE_UPDATE_MAX_DEPTH][VOICE_UPDATE_MAX_ZIPS][VOICE_UPDATE_NAME_LEN];

    /* Ban sao danh sach muc can xoa, tach theo do sau vi ham xoa goi de quy */
    char rmNames[VOICE_UPDATE_MAX_DEPTH][VOICE_UPDATE_MAX_ENTRIES][VOICE_UPDATE_NAME_LEN];

    /* Danh sach thu muc voice thu duoc sau khi giai nen xong */
    char voiceDirPath[VOICE_UPDATE_MAX_DIRS][VOICE_UPDATE_PATH_MAX];
    char voiceDirName[VOICE_UPDATE_MAX_DIRS][VOICE_UPDATE_NAME_LEN];
    int  voiceDirCount;

    char    cfgBuf[VOICE_UPDATE_CFG_BUF];
    uint8_t copyBuf[VOICE_UPDATE_COPY_BUF];
} VoiceUpdateCtx_t;

static VoiceUpdateCtx_t *g_ctx;

static portMUX_TYPE s_stateLock = portMUX_INITIALIZER_UNLOCKED;
static bool         s_busy;

/* ========================================================================= */
/* Tien ich chuoi                                                            */
/* ========================================================================= */

/* Chep co cat duoi. Dung thay snprintf("%s") khi nguon va dich cung co, vua go
 * canh bao -Wformat-truncation vua ro y la "chep ten". */
static void VoiceUpdate_CopyStr(char *dst, size_t size, const char *src)
{
    size_t len = strlen(src);

    if (size == 0) return;
    if (len >= size) len = size - 1;

    memcpy(dst, src, len);
    dst[len] = '\0';
}

static int VoiceUpdate_HasSuffix(const char *s, const char *suffix)
{
    size_t ls, lx;

    if (s == NULL || suffix == NULL) return 0;
    ls = strlen(s);
    lx = strlen(suffix);
    return (ls > lx && strcasecmp(s + ls - lx, suffix) == 0);
}

static int VoiceUpdate_HasSuffixMp3(const char *s)
{
    return VoiceUpdate_HasSuffix(s, VOICE_UPDATE_MP3_EXT);
}

/* Bo '/', khoang trang va '\r' o cuoi. config.txt soan tren Windows luon co '\r'. */
static void VoiceUpdate_CleanPath(char *s)
{
    int len;

    if (s == NULL) return;

    len = (int)strlen(s);
    while (len > 0)
    {
        char c = s[len - 1];
        if (c == '\r' || c == '\n' || c == ' ' || c == '\t' || c == '/')
        {
            s[--len] = '\0';
        }
        else
        {
            break;
        }
    }
}

/* "north_general.zip" -> "north_general". Tra ve 0 neu khong hop le. */
static int VoiceUpdate_StripZipExt(const char *name, char *out, size_t size)
{
    size_t len;

    if (!VoiceUpdate_HasSuffix(name, VOICE_UPDATE_ZIP_EXT)) return 0;

    len = strlen(name) - strlen(VOICE_UPDATE_ZIP_EXT);
    if (len == 0 || len >= size) return 0;

    memcpy(out, name, len);
    out[len] = '\0';
    return 1;
}

/* Lay thu muc cha cua mot duong dan file */
static int VoiceUpdate_ParentDir(const char *filePath, char *out, size_t size)
{
    char *slash;

    if (snprintf(out, size, "%s", filePath) >= (int)size) return 0;

    slash = strrchr(out, '/');
    if (slash == NULL || slash == out) return 0;

    *slash = '\0';
    return 1;
}

/* Duong dan dich: phai nam trong whitelist, duoi .mp3, du ngan */
static int VoiceUpdate_IsSafeDstPath(const char *path)
{
    int i;
    int count = sizeof(g_allowedPrefix) / sizeof(g_allowedPrefix[0]);

    if (path == NULL || strlen(path) >= VOICE_UPDATE_PATH_MAX) return 0;
    if (strstr(path, "..") != NULL)                            return 0;
    if (!VoiceUpdate_HasSuffixMp3(path))                       return 0;

    for (i = 0; i < count; i++)
    {
        if (strncmp(path, g_allowedPrefix[i], strlen(g_allowedPrefix[i])) == 0)
        {
            return 1;
        }
    }
    return 0;
}

static const char *VoiceUpdate_LookupDstDir(const char *folderName)
{
    int i;

    if (folderName == NULL || folderName[0] == '\0') return NULL;

    for (i = 0; i < (int)VOICE_FOLDER_MAP_COUNT; i++)
    {
        if (strcmp(g_folderMap[i].folderName, folderName) == 0)
        {
            return g_folderMap[i].dstDir;
        }
    }
    return NULL;
}

/* ========================================================================= */
/* Quet thu muc                                                              */
/* ========================================================================= */

static int VoiceUpdate_IsDotEntry(const char *name)
{
    return (strcmp(name, ".") == 0 || strcmp(name, "..") == 0);
}

static int VoiceUpdate_AlreadyListed(const char *name)
{
    int i;

    for (i = 0; i < g_ctx->scanCount; i++)
    {
        if (strcmp(g_ctx->scanList[i].name, name) == 0) return 1;
    }
    return 0;
}

/*
 * Liet ke cac muc nam TRUC TIEP trong dir. ext = NULL lay tat ca, nguoc lai chi
 * lay file co duoi do. Tra ve so muc tim duoc; thu muc rong hoac khong ton tai
 * deu cho 0 chu khong phai loi.
 *
 * SPIFFS khong co thu muc that: readdir() tra ve ca duong dan tuong doi
 * ("north_general/No1.mp3") va d_type luon la DT_REG. Cat tai dau '/' dau tien
 * de mo phong mot cap thu muc, va vi moi file trong thu muc con deu sinh ra mot
 * entry nen phai loc trung. Tren filesystem co thu muc that (FAT) thi d_name
 * khong chua '/', nhanh nay khong anh huong gi.
 */
static int VoiceUpdate_ScanIn(const char *dir, const char *ext)
{
    DIR           *d;
    struct dirent *e;

    g_ctx->scanCount = 0;

    d = opendir(dir);
    if (d == NULL)
    {
        ESP_LOGD(TAG, "cannot open %s (errno=%d)", dir, errno);
        return 0;
    }

    while ((e = readdir(d)) != NULL)
    {
        char        name[VOICE_UPDATE_NAME_LEN];
        const char *slash;
        size_t      len;
        int         isDir;

        if (VoiceUpdate_IsDotEntry(e->d_name)) continue;

        slash = strchr(e->d_name, '/');
        isDir = (slash != NULL) || (e->d_type == DT_DIR);
        len   = (slash != NULL) ? (size_t)(slash - e->d_name) : strlen(e->d_name);

        if (len == 0) continue;
        if (len >= sizeof(name))
        {
            ESP_LOGW(TAG, "name too long, ignored: %s/%s", dir, e->d_name);
            continue;
        }

        memcpy(name, e->d_name, len);
        name[len] = '\0';

        if (ext != NULL && (isDir || !VoiceUpdate_HasSuffix(name, ext))) continue;
        if (VoiceUpdate_AlreadyListed(name)) continue;

        if (g_ctx->scanCount >= VOICE_UPDATE_MAX_ENTRIES)
        {
            ESP_LOGW(TAG, "more than %d entries in %s, list truncated",
                     VOICE_UPDATE_MAX_ENTRIES, dir);
            break;
        }

        VoiceUpdate_CopyStr(g_ctx->scanList[g_ctx->scanCount].name,
                            VOICE_UPDATE_NAME_LEN, name);
        g_ctx->scanList[g_ctx->scanCount].isDir = isDir;
        g_ctx->scanCount++;
    }

    closedir(d);

    ESP_LOGD(TAG, "scan [%s] ext=%s count=%d", dir, (ext != NULL) ? ext : "*",
             g_ctx->scanCount);
    return g_ctx->scanCount;
}

/* Sao ket qua quet ra bo dem rieng. dirFlags = NULL neu khong can co dir. */
static int VoiceUpdate_Snapshot(char dest[][VOICE_UPDATE_NAME_LEN], int maxOut,
                                int *dirFlags)
{
    int i, n = 0;

    for (i = 0; i < g_ctx->scanCount && n < maxOut; i++)
    {
        VoiceUpdate_CopyStr(dest[n], VOICE_UPDATE_NAME_LEN, g_ctx->scanList[i].name);
        if (dirFlags != NULL) dirFlags[n] = g_ctx->scanList[i].isDir;
        n++;
    }
    return n;
}

/* ========================================================================= */
/* Thao tac file                                                             */
/* ========================================================================= */

/* 0 nghia la khong co file, file rong, hoac khong phai file thuong. */
static unsigned int VoiceUpdate_FileSize(const char *path)
{
    struct stat st;

    if (path == NULL || stat(path, &st) != 0) return 0;
    if (!S_ISREG(st.st_mode) || st.st_size <= 0) return 0;

    return (unsigned int)st.st_size;
}

static int VoiceUpdate_IsSpiffsPath(const char *path)
{
    const size_t rootLen = strlen(AUDIO_UNZIP_ROOT_PATH);

    return path != NULL &&
           strncmp(path, AUDIO_UNZIP_ROOT_PATH, rootLen) == 0 &&
           (path[rootLen] == '\0' || path[rootLen] == '/');
}

/* Tra ve 0 CHI KHI file thuc su vua bi xoa. */
static int VoiceUpdate_Unlink(const char *path)
{
    return (unlink(path) == 0) ? 0 : -1;
}

/*
 * Tao mot cap thu muc. SPIFFS la filesystem phang nen mkdir() luon tra ENOTSUP,
 * "thu muc" chi la mot phan cua ten file -> coi nhu thanh cong, giong cach
 * audio_Unzip.c dang lam.
 */
static int VoiceUpdate_MakeDir(const char *dir)
{
    struct stat st;

    if (mkdir(dir, 0775) == 0 || errno == EEXIST) return 0;
    if (stat(dir, &st) == 0 && S_ISDIR(st.st_mode)) return 0;
    if (VoiceUpdate_IsSpiffsPath(dir)) return 0;

    ESP_LOGE(TAG, "cannot create dir %s (errno=%d)", dir, errno);
    return -1;
}

static int VoiceUpdate_VerifyMp3(const char *path)
{
    unsigned char head[4] = {0};
    unsigned int  size    = VoiceUpdate_FileSize(path);
    size_t        len;
    FILE         *f;

    if (size < VOICE_UPDATE_MIN_MP3_SIZE || size > VOICE_UPDATE_MAX_MP3_SIZE)
    {
        ESP_LOGW(TAG, "bad size %u: %s", size, path);
        return 0;
    }

    f = fopen(path, "rb");
    if (f == NULL)
    {
        ESP_LOGW(TAG, "cannot open (errno=%d): %s", errno, path);
        return 0;
    }
    len = fread(head, 1, sizeof(head), f);
    fclose(f);

    if (len < 3)
    {
        ESP_LOGW(TAG, "cannot read header: %s", path);
        return 0;
    }

    if (head[0] == 'I' && head[1] == 'D' && head[2] == '3') return 1; /* ID3v2 */
    if (head[0] == 0xFF && (head[1] & 0xE0) == 0xE0)        return 1; /* frame sync */

    ESP_LOGW(TAG, "not an MP3 (%02X %02X %02X): %s",
             head[0], head[1], head[2], path);
    return 0;
}

static int VoiceUpdate_CopyFile(const char *src, const char *dst)
{
    unsigned int total  = VoiceUpdate_FileSize(src);
    unsigned int copied = 0;
    FILE        *in, *out;
    int          rc = 0;

    if (total == 0) return -1;

    in = fopen(src, "rb");
    if (in == NULL)
    {
        ESP_LOGE(TAG, "cannot open src (errno=%d): %s", errno, src);
        return -2;
    }

    (void)unlink(dst);
    out = fopen(dst, "wb");
    if (out == NULL)
    {
        ESP_LOGE(TAG, "cannot create dst (errno=%d): %s", errno, dst);
        fclose(in);
        return -3;
    }

    while (copied < total)
    {
        size_t n = fread(g_ctx->copyBuf, 1, sizeof(g_ctx->copyBuf), in);

        if (n == 0)
        {
            ESP_LOGE(TAG, "read fail at %u (errno=%d) src=%s", copied, errno, src);
            rc = -4;
            break;
        }
        if (fwrite(g_ctx->copyBuf, 1, n, out) != n)
        {
            ESP_LOGE(TAG, "write fail at %u (errno=%d) dst=%s", copied, errno, dst);
            rc = -5;
            break;
        }
        copied += (unsigned int)n;
    }

    fclose(in);
    if (fclose(out) != 0 && rc == 0)
    {
        ESP_LOGE(TAG, "cannot flush %s (errno=%d)", dst, errno);
        rc = -6;
    }

    if (rc == 0 && VoiceUpdate_FileSize(dst) != total)
    {
        ESP_LOGE(TAG, "size mismatch after copy: %s", dst);
        rc = -7;
    }
    if (rc != 0) (void)unlink(dst);

    return rc;
}

/*
 * Tao cay thu muc cha cho mot duong dan file.
 * "/spiffs/voice_multibank/voice_multibank_north/No9.mp3" -> tao
 * "/spiffs/voice_multibank" roi "/spiffs/voice_multibank/voice_multibank_north".
 */
static int VoiceUpdate_EnsureParentDir(const char *filePath)
{
    char dir[VOICE_UPDATE_PATH_MAX];
    int  i, len;

    if (!VoiceUpdate_ParentDir(filePath, dir, sizeof(dir))) return -1;

    len = (int)strlen(dir);
    for (i = 1; i <= len; i++)
    {
        char saved;

        if (dir[i] != '/' && dir[i] != '\0') continue;

        saved  = dir[i];
        dir[i] = '\0';

        /* Diem mount ("/spiffs") luon ton tai, khong can tao */
        if (strcmp(dir, AUDIO_UNZIP_ROOT_PATH) != 0 && VoiceUpdate_MakeDir(dir) != 0)
        {
            return -2;
        }

        dir[i] = saved;
    }
    return 0;
}

/*
 * Thay the mot file voice.
 * Chep ra file tam ngay canh file nguon roi moi doi ten de len dich, de mat
 * dien giua luc chep khong lam hong file voice dang dung.
 * force = 0: bo qua neu dich da co kich thuoc giong nguon (da ap dung roi).
 */
static int VoiceUpdate_ApplyOne(const char *srcPath, const char *dstPath, int force)
{
    char         srcDir[VOICE_UPDATE_PATH_MAX];
    char         tmpPath[VOICE_UPDATE_PATH_MAX];
    unsigned int srcSize;
    int          rc;

    srcSize = VoiceUpdate_FileSize(srcPath);
    if (srcSize == 0)
    {
        ESP_LOGW(TAG, "source missing: %s", srcPath);
        return -1;
    }
    if (!VoiceUpdate_VerifyMp3(srcPath)) return -2;

    if (!force && VoiceUpdate_FileSize(dstPath) == srcSize)
    {
        ESP_LOGI(TAG, "already applied, skip %s", dstPath);
        return 0;
    }

    if (VoiceUpdate_EnsureParentDir(dstPath) != 0) return -3;

    if (!VoiceUpdate_ParentDir(srcPath, srcDir, sizeof(srcDir))) return -4;
    if (snprintf(tmpPath, sizeof(tmpPath), "%s/%s", srcDir, VOICE_UPDATE_SWAP_NAME)
            >= (int)sizeof(tmpPath))
    {
        return -4;
    }

    /* Player giu fs_guard suot ca lan phat: doi den luot roi hang thay file,
     * neu khong se rut file ngay duoi chan pipeline dang doc no. */
    if (!fs_guard_take_timeout(pdMS_TO_TICKS(VOICE_UPDATE_FS_WAIT_MS)))
    {
        ESP_LOGW(TAG, "filesystem busy, skip %s", dstPath);
        return -5;
    }

    rc = VoiceUpdate_CopyFile(srcPath, tmpPath);
    if (rc == 0)
    {
        (void)unlink(dstPath); /* rename() khong ghi de file da ton tai */
        if (rename(tmpPath, dstPath) != 0)
        {
            ESP_LOGE(TAG, "rename %s -> %s failed (errno=%d)", tmpPath, dstPath, errno);
            (void)unlink(tmpPath);
            rc = -7;
        }
    }
    else
    {
        rc = -6;
    }

    fs_guard_give();

    if (rc == 0)
    {
        ESP_LOGI(TAG, "APPLIED %s -> %s (%u bytes)", srcPath, dstPath, srcSize);
    }
    return rc;
}

/* ========================================================================= */
/* config.txt (tuy chon)                                                     */
/* ========================================================================= */

static cJSON *VoiceUpdate_LoadConfig(const char *baseDir)
{
    char         cfgPath[VOICE_UPDATE_PATH_MAX];
    unsigned int size;
    size_t       len;
    FILE        *f;
    cJSON       *doc;

    snprintf(cfgPath, sizeof(cfgPath), "%s/%s", baseDir, VOICE_UPDATE_CONFIG_NAME);

    size = VoiceUpdate_FileSize(cfgPath);
    if (size == 0)
    {
        ESP_LOGI(TAG, "no config (or empty) at %s -> auto mode", cfgPath);
        return NULL;
    }
    if (size >= sizeof(g_ctx->cfgBuf))
    {
        ESP_LOGW(TAG, "config too large (%u) -> auto mode", size);
        return NULL;
    }

    f = fopen(cfgPath, "rb");
    if (f == NULL)
    {
        ESP_LOGW(TAG, "cannot read config (errno=%d) -> auto mode", errno);
        return NULL;
    }
    len = fread(g_ctx->cfgBuf, 1, sizeof(g_ctx->cfgBuf) - 1, f);
    fclose(f);

    if (len == 0)
    {
        ESP_LOGW(TAG, "empty config -> auto mode");
        return NULL;
    }
    g_ctx->cfgBuf[len] = '\0';

    doc = cJSON_Parse(g_ctx->cfgBuf);
    if (doc == NULL)
    {
        ESP_LOGW(TAG, "invalid JSON in config -> auto mode");
        return NULL;
    }
    ESP_LOGI(TAG, "config loaded from %s", cfgPath);
    return doc;
}

/*
 * So khop mot muc config voi duong dan nguon.
 *   entry.fr == srcPath  -> dst = entry.to                    (muc file)
 *   entry.fr == srcDir   -> dst = entry.to + "/" + fileName   (muc thu muc)
 */
static int VoiceUpdate_MatchEntry(cJSON *entry,
                                  const char *srcDir, const char *srcPath,
                                  const char *fileName,
                                  char *dstPath, size_t dstSize)
{
    cJSON *jFr, *jTo;
    char   fr[VOICE_UPDATE_PATH_MAX];
    char   to[VOICE_UPDATE_PATH_MAX];
    int    n;

    if (entry == NULL) return 0;

    jFr = cJSON_GetObjectItem(entry, "fr");
    jTo = cJSON_GetObjectItem(entry, "to");
    if (!cJSON_IsString(jFr) || !cJSON_IsString(jTo)) return 0;

    snprintf(fr, sizeof(fr), "%s", jFr->valuestring);
    snprintf(to, sizeof(to), "%s", jTo->valuestring);
    VoiceUpdate_CleanPath(fr);
    VoiceUpdate_CleanPath(to);

    if (strcmp(fr, srcPath) == 0)
    {
        n = snprintf(dstPath, dstSize, "%s", to);
        return (n > 0 && (size_t)n < dstSize);
    }

    if (strcmp(fr, srcDir) == 0)
    {
        n = snprintf(dstPath, dstSize, "%s/%s", to, fileName);
        return (n > 0 && (size_t)n < dstSize);
    }

    return 0;
}

/*
 * Uu tien: muc file trong config -> muc thu muc trong config -> rule tu dong.
 * Tra ve 1 neu dung duoc, 0 neu khong xac dinh duoc hoac dich khong hop le.
 */
static int VoiceUpdate_ResolveDst(cJSON *cfg,
                                  const char *srcDir, const char *srcPath,
                                  const char *folderName, const char *fileName,
                                  char *dstPath, size_t dstSize)
{
    const char *dstDir;
    cJSON      *item;
    int         found = 0;
    int         n;

    if (cfg != NULL)
    {
        if (cJSON_IsArray(cfg))
        {
            cJSON_ArrayForEach(item, cfg)
            {
                if (VoiceUpdate_MatchEntry(item, srcDir, srcPath, fileName,
                                           dstPath, dstSize))
                {
                    found = 1;
                    break;
                }
            }
        }
        else
        {
            found = VoiceUpdate_MatchEntry(cfg, srcDir, srcPath, fileName,
                                           dstPath, dstSize);
        }
    }

    if (!found)
    {
        dstDir = VoiceUpdate_LookupDstDir(folderName);
        if (dstDir == NULL)
        {
            ESP_LOGW(TAG, "folder '%s' is not a valid voice folder name, skipping %s",
                     (folderName != NULL) ? folderName : "(root)", srcPath);
            ESP_LOGW(TAG, "valid names are north|central|south + "
                          "_general|_default|_multibank");
            return 0;
        }
        n = snprintf(dstPath, dstSize, "%s/%s", dstDir, fileName);
        if (n <= 0 || (size_t)n >= dstSize)
        {
            ESP_LOGW(TAG, "dest path too long: %s/%s", dstDir, fileName);
            return 0;
        }
    }

    if (!VoiceUpdate_IsSafeDstPath(dstPath))
    {
        ESP_LOGW(TAG, "rejected dest %s", dstPath);
        return 0;
    }
    return 1;
}

/* ========================================================================= */
/* Giai nen long nhau                                                        */
/* ========================================================================= */

static void VoiceUpdate_RegisterDir(const char *fullPath, const char *name)
{
    int i;

    for (i = 0; i < g_ctx->voiceDirCount; i++)
    {
        if (strcmp(g_ctx->voiceDirPath[i], fullPath) == 0) return; /* da co */
    }
    if (g_ctx->voiceDirCount >= VOICE_UPDATE_MAX_DIRS)
    {
        ESP_LOGW(TAG, "too many folders, ignoring %s", fullPath);
        return;
    }

    VoiceUpdate_CopyStr(g_ctx->voiceDirPath[g_ctx->voiceDirCount],
                        VOICE_UPDATE_PATH_MAX, fullPath);
    VoiceUpdate_CopyStr(g_ctx->voiceDirName[g_ctx->voiceDirCount],
                        VOICE_UPDATE_NAME_LEN, name);
    g_ctx->voiceDirCount++;

    ESP_LOGI(TAG, "registered folder [%s] at %s", name, fullPath);
}

/*
 * Gom cac file .mp3 dang nam roi trong fromDir vao toDir.
 * Dung cho zip duoc nen phang (chi chon cac file roi nen), khi bung ra thi
 * file roi thang vao thu muc cha.
 * Tra ve so file da chuyen.
 */
static int VoiceUpdate_MoveLooseMp3(const char *fromDir, const char *toDir)
{
    char src[VOICE_UPDATE_PATH_MAX];
    char dst[VOICE_UPDATE_PATH_MAX];
    int  i, n, moved = 0;

    if (VoiceUpdate_ScanIn(fromDir, VOICE_UPDATE_MP3_EXT) <= 0) return 0;

    n = VoiceUpdate_Snapshot(g_ctx->fileNames, VOICE_UPDATE_MAX_ENTRIES, NULL);
    if (n == 0) return 0;

    if (VoiceUpdate_MakeDir(toDir) != 0) return -1;

    for (i = 0; i < n; i++)
    {
        snprintf(src, sizeof(src), "%s/%s", fromDir, g_ctx->fileNames[i]);
        snprintf(dst, sizeof(dst), "%s/%s", toDir,   g_ctx->fileNames[i]);

        (void)unlink(dst); /* rename() khong ghi de */
        if (rename(src, dst) != 0)
        {
            ESP_LOGW(TAG, "cannot move %s -> %s (errno=%d)", src, dst, errno);
            continue;
        }
        moved++;
    }

    ESP_LOGI(TAG, "moved %d loose mp3 into %s", moved, toDir);
    return moved;
}

/*
 * Quet *.zip trong dir, giai nen tung cai roi de quy xuong cap duoi.
 * Zip con bi xoa sau khi bung xong.
 */
static void VoiceUpdate_ExpandZips(const char *dir, int depth)
{
    char      zipPath[VOICE_UPDATE_PATH_MAX];
    char      subDir[VOICE_UPDATE_PATH_MAX];
    char      baseName[VOICE_UPDATE_NAME_LEN];
    int       i, n;
    esp_err_t ret;

    if (depth >= VOICE_UPDATE_MAX_DEPTH)
    {
        ESP_LOGW(TAG, "max depth %d reached at %s", depth, dir);
        return;
    }

    if (VoiceUpdate_ScanIn(dir, VOICE_UPDATE_ZIP_EXT) <= 0)
    {
        ESP_LOGI(TAG, "no inner zip in %s", dir);
        return;
    }

    /* Chot danh sach truoc: cac buoc ben duoi se quet lai scanList */
    n = VoiceUpdate_Snapshot(g_ctx->zipNames[depth], VOICE_UPDATE_MAX_ZIPS, NULL);

    for (i = 0; i < n; i++)
    {
        if (!VoiceUpdate_StripZipExt(g_ctx->zipNames[depth][i], baseName, sizeof(baseName)))
        {
            ESP_LOGW(TAG, "bad zip name %s", g_ctx->zipNames[depth][i]);
            continue;
        }

        snprintf(zipPath, sizeof(zipPath), "%s/%s", dir, g_ctx->zipNames[depth][i]);
        snprintf(subDir,  sizeof(subDir),  "%s/%s", dir, baseName);

        /* Giai nen thang vao thu muc cha, KHONG tao san subDir.
         * Nho vay folder.zip duoc nen tu ca thu muc folder/ se cho ra dung
         * folder/ chu khong bi long them mot cap thanh folder/folder/. */
        ret = Audio_UnzipArchive(zipPath, dir);
        ESP_LOGI(TAG, "unzip %s -> %s ret=%s", zipPath, dir, esp_err_to_name(ret));
        (void)unlink(zipPath);

        if (ret != ESP_OK) continue;

        if (VoiceUpdate_ScanIn(subDir, NULL) <= 0)
        {
            /* Zip nen phang: file vua bung ra dang nam roi o thu muc cha */
            if (VoiceUpdate_MoveLooseMp3(dir, subDir) <= 0)
            {
                ESP_LOGW(TAG, "%s produced no usable folder", zipPath);
                continue;
            }
        }

        VoiceUpdate_RegisterDir(subDir, baseName);
        VoiceUpdate_ExpandZips(subDir, depth + 1);
    }
}

/*
 * Do tim cac thu muc voice da co san (khong qua zip con).
 * Dung danh sach ten trong g_folderMap: chi can thu liet ke ben trong, co ket
 * qua tuc la thu muc ton tai.
 */
static int VoiceUpdate_DiscoverKnownDirs(const char *baseDir)
{
    char sub[VOICE_UPDATE_PATH_MAX];
    int  i, found = 0;

    for (i = 0; i < (int)VOICE_FOLDER_MAP_COUNT; i++)
    {
        snprintf(sub, sizeof(sub), "%s/%s", baseDir, g_folderMap[i].folderName);

        if (VoiceUpdate_ScanIn(sub, NULL) > 0)
        {
            VoiceUpdate_RegisterDir(sub, g_folderMap[i].folderName);
            found++;
        }
    }
    return found;
}

/* ========================================================================= */
/* Ap dung                                                                   */
/* ========================================================================= */

/*
 * Thay the tat ca file .mp3 nam truc tiep trong srcDir.
 * folderName dung de tra rule; truyen NULL khi cac file nam ngay goc goi
 * (khi do chi config.txt moi xac dinh duoc dich).
 */
static int VoiceUpdate_ApplyDir(const char *srcDir, const char *folderName,
                                cJSON *cfg, int force, int *pOk, int *pFail)
{
    char srcPath[VOICE_UPDATE_PATH_MAX];
    char dstPath[VOICE_UPDATE_PATH_MAX];
    int  i, fileCount;

    if (VoiceUpdate_ScanIn(srcDir, VOICE_UPDATE_MP3_EXT) <= 0)
    {
        ESP_LOGI(TAG, "no mp3 in %s", srcDir);
        return 0;
    }

    /* Chot danh sach truoc khi ap dung: cac buoc ben duoi se quet lai scanList */
    fileCount = VoiceUpdate_Snapshot(g_ctx->fileNames, VOICE_UPDATE_MAX_ENTRIES, NULL);

    for (i = 0; i < fileCount; i++)
    {
        if (snprintf(srcPath, sizeof(srcPath), "%s/%s", srcDir, g_ctx->fileNames[i])
                >= (int)sizeof(srcPath))
        {
            ESP_LOGW(TAG, "src path too long: %s/%s", srcDir, g_ctx->fileNames[i]);
            (*pFail)++;
            continue;
        }

        if (!VoiceUpdate_ResolveDst(cfg, srcDir, srcPath, folderName,
                                    g_ctx->fileNames[i], dstPath, sizeof(dstPath)))
        {
            (*pFail)++;
            continue;
        }

        if (VoiceUpdate_ApplyOne(srcPath, dstPath, force) == 0) (*pOk)++;
        else                                                    (*pFail)++;
    }

    return fileCount;
}

static int VoiceUpdate_ApplyAll(const char *baseDir, int force)
{
    cJSON *cfg;
    int    i, ok = 0, fail = 0, total = 0;

    if (g_ctx->voiceDirCount == 0)
    {
        ESP_LOGI(TAG, "no folder from inner zip, probing known names");
        VoiceUpdate_DiscoverKnownDirs(baseDir);
    }

    cfg = VoiceUpdate_LoadConfig(baseDir);

    for (i = 0; i < g_ctx->voiceDirCount; i++)
    {
        ESP_LOGI(TAG, "=== folder %s ===", g_ctx->voiceDirName[i]);
        total += VoiceUpdate_ApplyDir(g_ctx->voiceDirPath[i], g_ctx->voiceDirName[i],
                                      cfg, force, &ok, &fail);
    }

    /* Goi phang: mp3 nam ngay goc, khong co ten thu muc de tra rule nen bat
     * buoc phai co config.txt chi dinh dich. */
    if (total == 0)
    {
        ESP_LOGI(TAG, "nothing under folders, trying flat layout");
        total += VoiceUpdate_ApplyDir(baseDir, NULL, cfg, force, &ok, &fail);
    }

    if (cfg != NULL) cJSON_Delete(cfg);

    ESP_LOGI(TAG, "DONE folders=%d files=%d ok=%d fail=%d",
             g_ctx->voiceDirCount, total, ok, fail);
    return (fail == 0) ? 0 : -1;
}

/* ========================================================================= */
/* Xoa goi                                                                   */
/* ========================================================================= */

/*
 * Don rong dir theo chieu sau roi xoa chinh no.
 * unlink() khong xoa duoc mot "thu muc", nen cai gi khong unlink duoc thi di
 * sau vao don.
 *
 * Tren SPIFFS khong co thu muc that: don het file ben trong la ten thu muc bien
 * mat, con rmdir() thi luon tra ENOTSUP. Vi vay quet lai thay rong cung duoc
 * tinh la xoa xong.
 *
 * Tra ve 0 neu da xoa han thu muc, 1 neu chi don rong duoc.
 */
static int VoiceUpdate_RemoveTree(const char *dir, int depth)
{
    char path[VOICE_UPDATE_PATH_MAX];
    int  round, i, n;

    if (depth >= VOICE_UPDATE_MAX_DEPTH)
    {
        ESP_LOGW(TAG, "remove depth limit at %s", dir);
        return 1;
    }

    /* Vong 1 xoa file, vong 2 don not thu muc con vua tro thanh rong */
    for (round = 0; round < 2; round++)
    {
        if (VoiceUpdate_ScanIn(dir, NULL) <= 0) break;

        n = VoiceUpdate_Snapshot(g_ctx->rmNames[depth], VOICE_UPDATE_MAX_ENTRIES, NULL);
        if (n == 0) break;

        for (i = 0; i < n; i++)
        {
            snprintf(path, sizeof(path), "%s/%s", dir, g_ctx->rmNames[depth][i]);

            if (VoiceUpdate_Unlink(path) == 0) continue;

            /* Xoa truc tiep khong duoc: gan nhu chac chan la thu muc con dang
             * chua file. Di sau vao don, vong sau se thu xoa lai. */
            VoiceUpdate_RemoveTree(path, depth + 1);
        }
    }

    if (rmdir(dir) == 0 || errno == ENOENT) return 0;
    if (VoiceUpdate_ScanIn(dir, NULL) == 0) return 0; /* rong = coi nhu da xoa */

    ESP_LOGW(TAG, "cannot delete %s, left empty", dir);
    return 1;
}

/*
 * Kiem tra con noi dung that su khong (file, hoac thu muc con khong rong).
 * Thu muc rong khong xoa duoc thi khong tinh la con sot.
 */
static int VoiceUpdate_HasLeftoverFiles(const char *baseDir)
{
    char sub[VOICE_UPDATE_PATH_MAX];
    int  i, n;

    if (VoiceUpdate_ScanIn(baseDir, NULL) <= 0) return 0;

    n = VoiceUpdate_Snapshot(g_ctx->fileNames, VOICE_UPDATE_MAX_ENTRIES,
                             g_ctx->fileIsDir);

    for (i = 0; i < n; i++)
    {
        if (!g_ctx->fileIsDir[i]) return 1;

        snprintf(sub, sizeof(sub), "%s/%s", baseDir, g_ctx->fileNames[i]);
        if (VoiceUpdate_ScanIn(sub, NULL) > 0) return 1;
    }
    return 0;
}

/* Don sach thu muc goi. Xoa han neu he thong cho phep, khong thi de lai rong. */
static void VoiceUpdate_RemoveStage(const char *baseDir)
{
    g_ctx->voiceDirCount = 0;

    if (VoiceUpdate_ScanIn(baseDir, NULL) <= 0)
    {
        /* Rong san hoac khong ton tai: thu xoa mot lan, khong canh bao */
        (void)rmdir(baseDir);
        return;
    }

    ESP_LOGI(TAG, "clearing package folder %s", baseDir);

    if (VoiceUpdate_RemoveTree(baseDir, 0) == 0)
    {
        ESP_LOGI(TAG, "removed %s", baseDir);
    }
    else if (!VoiceUpdate_HasLeftoverFiles(baseDir))
    {
        ESP_LOGI(TAG, "%s emptied and kept (folder cannot be deleted)", baseDir);
    }
    else
    {
        ESP_LOGW(TAG, "%s still has content", baseDir);
    }
}

/*
 * Neu voice_VNPT.zip duoc nen tu ca thu muc me thi sau khi bung se thanh
 * /spiffs/voice_VNPT/voice_VNPT. Ham nay tra ve thu muc goi that su.
 */
static void VoiceUpdate_ResolvePkgDir(const char *baseDir, char *out, size_t size)
{
    const char *name;
    char        inner[VOICE_UPDATE_PATH_MAX];

    name = strrchr(baseDir, '/');
    name = (name != NULL) ? (name + 1) : baseDir;

    snprintf(inner, sizeof(inner), "%s/%s", baseDir, name);

    if (VoiceUpdate_ScanIn(inner, NULL) > 0)
    {
        ESP_LOGI(TAG, "wrapper folder detected, package root = %s", inner);
        VoiceUpdate_CopyStr(out, size, inner);
        return;
    }

    VoiceUpdate_CopyStr(out, size, baseDir);
}

/* ========================================================================= */
/* Diem vao                                                                  */
/* ========================================================================= */

static int VoiceUpdate_Run(void)
{
    char         baseDir[VOICE_UPDATE_PATH_MAX];
    unsigned int zipSize;
    esp_err_t    ret;
    int          applyRet;

    g_ctx->voiceDirCount = 0;

    /* Thu muc giai nen lay theo ten file zip:
     * /spiffs/voice_VNPT.zip -> /spiffs/voice_VNPT */
    if (!VoiceUpdate_StripZipExt(PATH_VOICE_UPDATE_ZIP, baseDir, sizeof(baseDir)))
    {
        ESP_LOGE(TAG, "bad zip path %s", PATH_VOICE_UPDATE_ZIP);
        return VOICE_UPDATE_ERR_NO_ZIP;
    }

    zipSize = VoiceUpdate_FileSize(PATH_VOICE_UPDATE_ZIP);

    if (zipSize <= VOICE_UPDATE_MIN_ZIP_SIZE)
    {
        /* Khong co goi moi thi khong lam gi ca, va tuyet doi khong tao thu muc.
         * Goi cu da bi xoa ngay sau khi ap dung xong nen cung khong con gi de lam. */
        ESP_LOGI(TAG, "no zip at %s, nothing to do", PATH_VOICE_UPDATE_ZIP);

        /* Phong truong hop lan truoc mat dien giua chung lam sot lai noi dung.
         * Thu muc rong khong xoa duoc thi bo qua, tranh don lai moi lan boot. */
        if (VoiceUpdate_HasLeftoverFiles(baseDir))
        {
            ESP_LOGI(TAG, "leftover package found, cleaning up");
            VoiceUpdate_RemoveStage(baseDir);
        }
        return VOICE_UPDATE_ERR_NO_ZIP;
    }

    ESP_LOGI(TAG, "found %s (%u bytes) -> extract to %s",
             PATH_VOICE_UPDATE_ZIP, zipSize, baseDir);

    VoiceUpdate_RemoveStage(baseDir); /* bo goi cu neu con sot */

    if (VoiceUpdate_MakeDir(baseDir) != 0) return VOICE_UPDATE_ERR_UNZIP;

    ret = Audio_UnzipArchive(PATH_VOICE_UPDATE_ZIP, baseDir);
    ESP_LOGI(TAG, "unzip %s -> %s ret=%s", PATH_VOICE_UPDATE_ZIP, baseDir,
             esp_err_to_name(ret));

    /* Luon xoa zip: neu khong, moi lan boot lai giai nen lai vo ich va mot goi
     * hong se lam thiet bi lap vo han. */
    (void)unlink(PATH_VOICE_UPDATE_ZIP);

    if (ret == ESP_OK)
    {
        char pkgDir[VOICE_UPDATE_PATH_MAX];

        VoiceUpdate_ResolvePkgDir(baseDir, pkgDir, sizeof(pkgDir));

        /* Bung tiep cac zip con: north_general.zip -> <pkgDir>/north_general/ */
        VoiceUpdate_ExpandZips(pkgDir, 0);
        applyRet = (VoiceUpdate_ApplyAll(pkgDir, 1 /* goi moi thi ghi de vo dieu kien */) == 0)
                       ? VOICE_UPDATE_OK
                       : VOICE_UPDATE_ERR_APPLY;
    }
    else
    {
        ESP_LOGE(TAG, "unzip failed, dropping package");
        applyRet = VOICE_UPDATE_ERR_UNZIP;
    }

    /* Da ap dung xong (hoac that bai): xoa het dau vet trong /spiffs */
    VoiceUpdate_RemoveStage(baseDir);

    return applyRet;
}

static bool VoiceUpdate_Claim(void)
{
    bool claimed = false;

    portENTER_CRITICAL(&s_stateLock);
    if (!s_busy)
    {
        s_busy  = true;
        claimed = true;
    }
    portEXIT_CRITICAL(&s_stateLock);

    return claimed;
}

static void VoiceUpdate_Release(void)
{
    portENTER_CRITICAL(&s_stateLock);
    s_busy = false;
    portEXIT_CRITICAL(&s_stateLock);
}

int VoiceUpdate_CheckAndApply(void)
{
    int ret;

    if (!VoiceUpdate_Claim())
    {
        ESP_LOGW(TAG, "already running, skip");
        return VOICE_UPDATE_ERR_BUSY;
    }

    ESP_LOGI(TAG, ">>> start");

    g_ctx = calloc(1, sizeof(*g_ctx));
    if (g_ctx == NULL)
    {
        ESP_LOGE(TAG, "not enough memory for the %u-byte workspace",
                 (unsigned int)sizeof(*g_ctx));
        ret = VOICE_UPDATE_ERR_NO_MEM;
    }
    else
    {
        ret = VoiceUpdate_Run();
        free(g_ctx);
        g_ctx = NULL;
    }

    ESP_LOGI(TAG, "<<< end (ret=%d)", ret);
    VoiceUpdate_Release();
    return ret;
}

/* Ket qua cua lan chay tren task rieng. Chi mot lan chay tai mot thoi diem
 * (VoiceUpdate_Claim) nen mot bien la du. */
static volatile int s_startupResult = VOICE_UPDATE_ERR_TASK;

static void VoiceUpdate_Task(void *arg)
{
    TaskHandle_t caller = (TaskHandle_t)arg;

    s_startupResult = VoiceUpdate_CheckAndApply();

    xTaskNotifyGive(caller);
    vTaskDelete(NULL);
}

int VoiceUpdate_Startup(void)
{
    BaseType_t created;

    s_startupResult = VOICE_UPDATE_ERR_TASK;

    created = xTaskCreate(VoiceUpdate_Task,
                          "voice_update",
                          VOICE_UPDATE_TASK_STACK,
                          xTaskGetCurrentTaskHandle(),
                          VOICE_UPDATE_TASK_PRIO,
                          NULL);
    if (created != pdPASS)
    {
        ESP_LOGE(TAG, "cannot create voice update task (out of memory)");
        return VOICE_UPDATE_ERR_TASK;
    }

    /* Cho xong de ban va co hieu luc truoc khi thiet bi phat cau dau tien. */
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    return s_startupResult;
}

/* ========================================================================= */
/* Version cua goi voice general                                             */
/*                                                                           */
/* Doc/ghi doc lap voi phan cap nhat o tren (khong dung g_ctx) vi con duoc goi */
/* tu luc dung bao cao trang thai len server.                                */
/* ========================================================================= */

/* Cache de con bao cao dung version khi filesystem dang ban (player giu
 * fs_guard suot lan phat) - fallback ve default luc do la bao sai. */
static char s_audioVersion[AUDIO_VERSION_LEN] = AUDIO_VERSION_DEFAULT;

int Audio_WriteVersion(const char *vsAddressFilePath, const char *version)
{
    char   tmpPath[VOICE_UPDATE_PATH_MAX];
    size_t len;
    FILE  *f;
    int    rc = 0;

    if (vsAddressFilePath == NULL || vsAddressFilePath[0] == '\0' ||
        version == NULL || version[0] == '\0')
    {
        ESP_LOGE(TAG, "Audio_WriteVersion: invalid parameter");
        return -1;
    }

    len = strlen(version);
    if (snprintf(tmpPath, sizeof(tmpPath), "%s.tmp", vsAddressFilePath)
            >= (int)sizeof(tmpPath))
    {
        ESP_LOGE(TAG, "Audio_WriteVersion: path too long: %s", vsAddressFilePath);
        return -1;
    }

    if (!fs_guard_take_timeout(pdMS_TO_TICKS(VOICE_UPDATE_FS_WAIT_MS)))
    {
        ESP_LOGW(TAG, "filesystem busy, cannot write audio version");
        return -2;
    }

    /* Ghi ra file tam roi doi ten de len: mat dien giua chung chi hong file tam,
     * file version cu van con nguyen. */
    f = fopen(tmpPath, "wb");
    if (f == NULL)
    {
        rc = -3;
    }
    else
    {
        if (fwrite(version, 1, len, f) != len) rc = -4;
        if (fclose(f) != 0)                    rc = -4;

        if (rc == 0)
        {
            (void)unlink(vsAddressFilePath); /* rename() khong ghi de */
            if (rename(tmpPath, vsAddressFilePath) != 0) rc = -5;
        }
        if (rc != 0) (void)unlink(tmpPath);
    }

    fs_guard_give();

    if (rc != 0)
    {
        ESP_LOGE(TAG, "failed to write audio version '%s' to %s (rc=%d errno=%d)",
                 version, vsAddressFilePath, rc, errno);
        return rc;
    }

    VoiceUpdate_CopyStr(s_audioVersion, sizeof(s_audioVersion), version);
    ESP_LOGI(TAG, "audio version updated: %s", s_audioVersion);
    return 0;
}

/*
 * Quy version ve mac dinh va ghi lai file.
 * Cache duoc dat TRUOC va khong phu thuoc ket qua ghi file: quyet dinh "version
 * la AUDIO_VERSION_DEFAULT" da dung roi, ghi file chi de lan boot sau khoi phai
 * quy doi lai. Ghi hong thi bao cao van dung, chi la lan sau quy doi lai thoi.
 */
static const char *VoiceUpdate_FallbackToDefaultVersion(const char *path)
{
    VoiceUpdate_CopyStr(s_audioVersion, sizeof(s_audioVersion), AUDIO_VERSION_DEFAULT);
    Audio_WriteVersion(path, AUDIO_VERSION_DEFAULT);
    return s_audioVersion;
}

const char *Audio_ReadVersion(const char *vsAddressFilePath)
{
    char   buf[128];
    char  *pVer;
    size_t len = 0;
    FILE  *f;

    if (vsAddressFilePath == NULL || vsAddressFilePath[0] == '\0') return s_audioVersion;

    if (!fs_guard_take_timeout(pdMS_TO_TICKS(VOICE_UPDATE_FS_READ_MS)))
    {
        ESP_LOGW(TAG, "filesystem busy, reporting cached audio version %s", s_audioVersion);
        return s_audioVersion;
    }

    f = fopen(vsAddressFilePath, "rb");
    if (f != NULL)
    {
        len = fread(buf, 1, sizeof(buf) - 1, f);
        fclose(f);
    }
    fs_guard_give();

    if (f == NULL)
    {
        ESP_LOGW(TAG, "audio version file not found: %s -> %s",
                 vsAddressFilePath, AUDIO_VERSION_DEFAULT);
        return VoiceUpdate_FallbackToDefaultVersion(vsAddressFilePath);
    }

    buf[len] = '\0';

    /* Cat CR/LF/space/tab thua hai dau, file text thuong ghi kem xuong dong */
    while (len > 0 &&
           (buf[len - 1] == '\r' || buf[len - 1] == '\n' ||
            buf[len - 1] == ' '  || buf[len - 1] == '\t'))
    {
        buf[--len] = '\0';
    }
    pVer = buf;
    while (*pVer == '\r' || *pVer == '\n' || *pVer == ' ' || *pVer == '\t') pVer++;

    /* File ton tai nhung rong (vd mat dien luc dang ghi) -> tao lai voi mac dinh */
    if (pVer[0] == '\0')
    {
        ESP_LOGW(TAG, "audio version file is empty: %s", vsAddressFilePath);
        return VoiceUpdate_FallbackToDefaultVersion(vsAddressFilePath);
    }

    /* May lo cu ghi AUDIO_VERSION_LEGACY -> chuyen sang chuan version cua lo moi */
    if (strcmp(pVer, AUDIO_VERSION_LEGACY) == 0)
    {
        ESP_LOGI(TAG, "legacy audio version detected: %s -> %s",
                 pVer, AUDIO_VERSION_DEFAULT);
        return VoiceUpdate_FallbackToDefaultVersion(vsAddressFilePath);
    }

    VoiceUpdate_CopyStr(s_audioVersion, sizeof(s_audioVersion), pVer);
    ESP_LOGD(TAG, "audio version: %s", s_audioVersion);
    return s_audioVersion;
}
