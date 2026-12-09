#include "mod_net.h"
#include "mod_ui.h"
#include "mod_audio.h"
#include "mod_storage.h"
#include "mod_settings.h"
#include "mod_usb.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdarg.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"

#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_log.h"
#include "esp_sntp.h"
#include "esp_system.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_http_server.h"
#include "lwip/inet.h"

#include "ff.h"

#define NET_TAG             "mod_net"
#define AP_SSID             "ESP32S3-MusicBox"
#define AP_PASS             "12345678"
#define WIFI_CONNECTED_BIT  BIT0
#define WIFI_FAIL_BIT       BIT1
#define WIFI_MAX_RETRY      5

static EventGroupHandle_t s_wifi_events = NULL;
static int s_retry_num = 0;
static char s_ip[16] = "0.0.0.0";
static bool s_sta_connected = false;
static bool s_sntp_started = false;
static httpd_handle_t s_httpd = NULL;

/* ------------------------------------------------------------------ */
/* 工具函数                                                            */
/* ------------------------------------------------------------------ */

static int buf_appendf(char *buf, int size, int pos, const char *fmt, ...)
{
    va_list ap;

    if (pos >= size - 1)
    {
        return size - 1;
    }

    va_start(ap, fmt);
    int n = vsnprintf(buf + pos, (size_t)(size - pos), fmt, ap);
    va_end(ap);

    if (n < 0)
    {
        return pos;
    }

    if (pos + n >= size)
    {
        return size - 1;
    }

    return pos + n;
}

static void url_decode(const char *src, char *dst, size_t len)
{
    size_t di = 0;

    while (*src != '\0' && di + 1 < len)
    {
        if (*src == '%' && isxdigit((unsigned char)src[1]) && isxdigit((unsigned char)src[2]))
        {
            char hex[3] = { src[1], src[2], 0 };
            dst[di++] = (char)strtol(hex, NULL, 16);
            src += 3;
        }
        else if (*src == '+')
        {
            dst[di++] = ' ';
            src++;
        }
        else
        {
            dst[di++] = *src++;
        }
    }

    dst[di] = '\0';
}

static bool query_get(httpd_req_t *req, const char *key, char *out, size_t out_len)
{
    char query[256];
    char raw[256];

    if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK)
    {
        return false;
    }

    if (httpd_query_key_value(query, key, raw, sizeof(raw)) != ESP_OK)
    {
        return false;
    }

    url_decode(raw, out, out_len);
    return true;
}

static const char *dir_base(const char *dir)
{
    if (dir == NULL || dir[0] == '\0' || strcmp(dir, "music") == 0) return MOD_MUSIC_DIR;
    if (strcmp(dir, "record") == 0) return MOD_RECORD_DIR;
    if (strcmp(dir, "picture") == 0) return MOD_PICTURE_DIR;
    if (strcmp(dir, "photo") == 0) return MOD_PHOTO_DIR;
    return NULL;
}

static bool name_ok(const char *name)
{
    return name != NULL && name[0] != '\0' &&
           strstr(name, "/") == NULL && strstr(name, "\\") == NULL &&
           strstr(name, "..") == NULL && strlen(name) < MOD_FILE_NAME_LEN;
}

static bool build_path(const char *dir, const char *name, char *path, size_t len)
{
    const char *base = dir_base(dir);

    if (base == NULL || !name_ok(name))
    {
        return false;
    }

    if (strlen(base) + 1 + strlen(name) >= len)
    {
        return false;
    }

    strcpy(path, base);
    strcat(path, "/");
    strcat(path, name);

    return true;
}

static esp_err_t http_reply_usb_busy(httpd_req_t *req)
{
    httpd_resp_set_status(req, "503 Service Unavailable");
    return httpd_resp_sendstr(req, "device is in usb mode");
}

static void net_set_timezone(void)
{
    setenv("TZ", "CST-8", 1);
    tzset();
}

static void net_start_sntp(void)
{
    if (s_sntp_started)
    {
        return;
    }

    esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "ntp.aliyun.com");
    esp_sntp_setservername(1, "cn.pool.ntp.org");
    esp_sntp_init();
    s_sntp_started = true;
    ESP_LOGI(NET_TAG, "SNTP started");
}

/* ------------------------------------------------------------------ */
/* WiFi                                                                */
/* ------------------------------------------------------------------ */

static bool wifi_load_cred(char *ssid, size_t ssid_len, char *pass, size_t pass_len)
{
    nvs_handle_t handle;

    ssid[0] = '\0';
    pass[0] = '\0';

    if (nvs_open("wifi", NVS_READONLY, &handle) != ESP_OK)
    {
        return false;
    }

    size_t len1 = ssid_len;
    size_t len2 = pass_len;
    esp_err_t e1 = nvs_get_str(handle, "ssid", ssid, &len1);
    esp_err_t e2 = nvs_get_str(handle, "pass", pass, &len2);
    nvs_close(handle);

    return (e1 == ESP_OK && e2 == ESP_OK && ssid[0] != '\0');
}

static void wifi_save_cred(const char *ssid, const char *pass)
{
    nvs_handle_t handle;

    if (nvs_open("wifi", NVS_READWRITE, &handle) != ESP_OK)
    {
        return;
    }

    nvs_set_str(handle, "ssid", ssid);
    nvs_set_str(handle, "pass", pass);
    nvs_commit(handle);
    nvs_close(handle);
}

static void net_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START)
    {
        esp_wifi_connect();
    }
    else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED)
    {
        s_sta_connected = false;

        if (s_retry_num++ < WIFI_MAX_RETRY)
        {
            esp_wifi_connect();
        }
        else if (s_wifi_events != NULL)
        {
            xEventGroupSetBits(s_wifi_events, WIFI_FAIL_BIT);
        }
    }
    else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP)
    {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)data;

        strncpy(s_ip, inet_ntoa(event->ip_info.ip), sizeof(s_ip) - 1);
        s_ip[sizeof(s_ip) - 1] = '\0';
        s_sta_connected = true;
        s_retry_num = 0;
        ESP_LOGI(NET_TAG, "got ip: %s", s_ip);

        net_set_timezone();
        net_start_sntp();

        if (s_wifi_events != NULL)
        {
            xEventGroupSetBits(s_wifi_events, WIFI_CONNECTED_BIT);
        }
    }
}

#define WIFI_CHECK(expr)                                                        \
    do {                                                                        \
        esp_err_t err_ = (expr);                                                \
        if (err_ != ESP_OK) {                                                   \
            ESP_LOGE(NET_TAG, #expr " failed: %d", err_);                      \
            return false;                                                       \
        }                                                                       \
    } while (0)

static bool wifi_start_ap(void)
{
    wifi_config_t ap_cfg;

    memset(&ap_cfg, 0, sizeof(ap_cfg));
    strncpy((char *)ap_cfg.ap.ssid, AP_SSID, sizeof(ap_cfg.ap.ssid) - 1);
    ap_cfg.ap.ssid_len = strlen(AP_SSID);
    strncpy((char *)ap_cfg.ap.password, AP_PASS, sizeof(ap_cfg.ap.password) - 1);
    ap_cfg.ap.max_connection = 4;
    ap_cfg.ap.authmode = WIFI_AUTH_WPA2_PSK;
    ap_cfg.ap.channel = 1;

    WIFI_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    WIFI_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap_cfg));
    WIFI_CHECK(esp_wifi_start());

    strncpy(s_ip, "192.168.4.1", sizeof(s_ip) - 1);
    ESP_LOGI(NET_TAG, "softap started: %s", AP_SSID);

    return true;
}

static bool wifi_start(void)
{
    char ssid[33] = {0};
    char pass[65] = {0};

    s_wifi_events = xEventGroupCreate();

    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_err_t err = esp_wifi_init(&init_cfg);

    if (err != ESP_OK)
    {
        ESP_LOGE(NET_TAG, "esp_wifi_init failed: %d, wifi disabled", err);
        return false;
    }

    WIFI_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, net_event_handler, NULL));
    WIFI_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, net_event_handler, NULL));

    if (wifi_load_cred(ssid, sizeof(ssid), pass, sizeof(pass)))
    {
        wifi_config_t sta_cfg;

        memset(&sta_cfg, 0, sizeof(sta_cfg));
        strncpy((char *)sta_cfg.sta.ssid, ssid, sizeof(sta_cfg.sta.ssid) - 1);
        strncpy((char *)sta_cfg.sta.password, pass, sizeof(sta_cfg.sta.password) - 1);
        sta_cfg.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;

        WIFI_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
        WIFI_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sta_cfg));
        WIFI_CHECK(esp_wifi_start());

        EventBits_t bits = xEventGroupWaitBits(s_wifi_events,
                                               WIFI_CONNECTED_BIT | WIFI_FAIL_BIT,
                                               pdFALSE, pdFALSE, pdMS_TO_TICKS(15000));

        if ((bits & WIFI_CONNECTED_BIT) != 0)
        {
            return true;
        }

        ESP_LOGW(NET_TAG, "sta connect failed, fallback to softap");
        esp_wifi_stop();
    }

    return wifi_start_ap();
}

/* ------------------------------------------------------------------ */
/* HTTP 接口                                                           */
/* ------------------------------------------------------------------ */

static const char *s_html_page =
    "<!doctype html><html><head><meta charset=\"utf-8\">"
    "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
    "<title>ESP32-S3 随身听</title>"
    "<style>body{font-family:sans-serif;margin:0;background:#10141a;color:#e8ecf1}"
    "header{padding:12px;background:#1b2029}h1{margin:0;font-size:18px}"
    ".wrap{padding:12px}.card{background:#1b2029;border-radius:10px;padding:12px;margin-bottom:12px}"
    "button{background:#2f80ed;color:#fff;border:0;border-radius:8px;padding:8px 12px;margin:4px 4px 4px 0}"
    "input[type=text],input[type=password]{width:100%;padding:8px;border-radius:8px;border:1px solid #333;"
    "background:#0e1116;color:#fff;margin:4px 0}"
    "li{list-style:none;display:flex;justify-content:space-between;align-items:center;padding:6px 0;"
    "border-bottom:1px solid #232a35}.small{color:#8b95a5;font-size:12px}a{color:#7cc4ff;margin-left:8px}"
    "</style></head><body>"
    "<header><h1>ESP32-S3 随身听</h1><div id=\"st\" class=\"small\">加载中...</div></header>"
    "<div class=\"wrap\">"
    "<div class=\"card\"><b>播放控制</b><div>"
    "<button onclick=\"api('prev')\">上一首</button>"
    "<button onclick=\"api('pp')\">播放/暂停</button>"
    "<button onclick=\"api('next')\">下一首</button>"
    "<button onclick=\"api('vol-')\">音量-</button>"
    "<button onclick=\"api('vol+')\">音量+</button>"
    "<button onclick=\"api('rec')\">录音开关</button></div></div>"
    "<div class=\"card\"><b>音乐文件 (/music)</b><ul id=\"list\"></ul>"
    "<input type=\"file\" id=\"f\"><button onclick=\"up()\">上传到 /music</button>"
    "<div id=\"up\" class=\"small\"></div></div>"
    "<div class=\"card\"><b>设置</b>"
    "<div>音量 <button onclick=\"stepVol(-5)\">-</button><span id=\"sv\"></span>"
    "<button onclick=\"stepVol(5)\">+</button></div>"
    "<div>播放模式 <button onclick=\"nextMode()\"><span id=\"smode\"></span></button></div>"
    "<div>输出通道 <button onclick=\"nextOut()\"><span id=\"sout\"></span></button></div>"
    "<div>主题 <button onclick=\"tog('theme')\"><span id=\"stheme\"></span></button></div>"
    "<div>自动主题 <button onclick=\"tog('auto')\"><span id=\"sauto\"></span></button></div>"
    "<div>摇一摇切歌 <button onclick=\"tog('shake')\"><span id=\"sshake\"></span></button></div>"
    "<div>按键提示音 <button onclick=\"tog('beep')\"><span id=\"sbeep\"></span></button></div>"
    "</div>"
    "<div class=\"card\"><b>WiFi 设置</b><div class=\"small\">当前: <span id=\"wifi\"></span></div>"
    "<input type=\"text\" id=\"ssid\" placeholder=\"WiFi 名称\">"
    "<input type=\"password\" id=\"pass\" placeholder=\"WiFi 密码\">"
    "<button onclick=\"savewifi()\">保存并重启</button></div>"
    "<div class=\"card small\">热点: ESP32S3-MusicBox / 12345678；BLE: ESP32S3-MusicBox</div>"
    "</div><script>"
    "function api(c){fetch('/api?cmd='+c)}"
    "function load(){fetch('/files?dir=music').then(r=>r.json()).then(j=>{"
    "let el=document.getElementById('list');el.innerHTML='';"
    "j.files.forEach(f=>{let li=document.createElement('li');"
    "let n=document.createElement('span');n.innerText=f.name;li.appendChild(n);"
    "let sp=document.createElement('span');"
    "let b=document.createElement('button');b.innerText='播放';b.onclick=()=>play(f.name);sp.appendChild(b);"
    "let a=document.createElement('a');a.href='/download?dir=music&f='+encodeURIComponent(f.name);"
    "a.innerText='下载';sp.appendChild(a);"
    "let d=document.createElement('button');d.innerText='删除';d.onclick=()=>del(f.name);sp.appendChild(d);"
    "li.appendChild(sp);el.appendChild(li)})})}"
    "function play(n){fetch('/play?f='+encodeURIComponent(n))}"
    "function del(n){if(confirm('删除 '+n+' ?')){fetch('/delete?dir=music&f='+encodeURIComponent(n)).then(load)}}"
    "function up(){let f=document.getElementById('f').files[0];if(!f)return;"
    "fetch('/upload?dir=music&f='+encodeURIComponent(f.name),{method:'POST',body:f})"
    ".then(r=>r.text()).then(t=>{document.getElementById('up').innerText=t;load()})}"
    "function savewifi(){let s=document.getElementById('ssid').value,p=document.getElementById('pass').value;"
    "fetch('/wifi',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},"
    "body:'ssid='+encodeURIComponent(s)+'&pass='+encodeURIComponent(p)}).then(r=>r.text()).then(t=>alert(t))}"
    "function status(){fetch('/status').then(r=>r.json()).then(j=>{"
    "S.vol=j.vol;S.mode=j.mode;S.theme=j.theme;S.auto=j.auto;S.shake=j.shake;S.beep=j.beep;S.out=j.out;"
    "document.getElementById('st').innerText='状态: '+j.state+'  曲目: '+j.song+'  音量: '+j.vol;"
    "document.getElementById('wifi').innerText=j.ip+' ('+(j.sta?'STA':'AP')+')';"
    "document.getElementById('sv').innerText=j.vol;"
    "document.getElementById('smode').innerText=['列表循环','单曲循环','随机播放'][j.mode]||'-';"
    "document.getElementById('sout').innerText=['喇叭','耳机','两者'][j.out]||'-';"
    "document.getElementById('stheme').innerText=j.theme?'亮色':'暗色';"
    "document.getElementById('sauto').innerText=j.auto?'开':'关';"
    "document.getElementById('sshake').innerText=j.shake?'开':'关';"
    "document.getElementById('sbeep').innerText=j.beep?'开':'关';"
    "})}"
    "let S={vol:0,mode:0,theme:0,auto:0,shake:0,beep:0,out:0};"
    "function setSet(k,v){fetch('/set?k='+k+'&v='+v).then(status)}"
    "function tog(k){setSet(k,S[k]?0:1)}"
    "function nextMode(){setSet('mode',((S.mode||0)+1)%3)}"
    "function nextOut(){setSet('out',((S.out||0)+1)%3)}"
    "function stepVol(d){let v=(S.vol||0)+d;if(v<0)v=0;if(v>30)v=30;setSet('vol',v)}"
    "load();status();setInterval(status,3000);"
    "</script></body></html>";

static esp_err_t http_root(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_sendstr(req, s_html_page);
}

static esp_err_t http_status(httpd_req_t *req)
{
    char json[512];
    char song[MOD_FILE_NAME_LEN] = "";
    const char *path = mod_audio_current_path();
    const char *slash = path ? strrchr(path, '/') : NULL;
    const char *state_str = "idle";

    if (slash != NULL)
    {
        strncpy(song, slash + 1, sizeof(song) - 1);
    }
    else if (path != NULL)
    {
        strncpy(song, path, sizeof(song) - 1);
    }

    switch (mod_audio_state())
    {
        case MOD_AUDIO_PLAYING:   state_str = "playing"; break;
        case MOD_AUDIO_PAUSED:    state_str = "paused"; break;
        case MOD_AUDIO_RECORDING: state_str = "recording"; break;
        default:                  state_str = "idle"; break;
    }

    int pos = 0;
    pos = buf_appendf(json, sizeof(json), pos,
                      "{\"state\":\"%s\",\"song\":\"%.80s\",\"vol\":%d,\"ip\":\"%s\",\"sta\":%s,\"sd\":%s,"
                      "\"mode\":%d,\"theme\":%d,\"auto\":%d,\"shake\":%d,\"beep\":%d,\"out\":%d}",
                      state_str, song[0] ? song : "-", mod_audio_volume(), s_ip,
                      s_sta_connected ? "true" : "false",
                      mod_storage_is_mounted() ? "true" : "false",
                      mod_settings_get()->play_mode,
                      mod_settings_get()->theme,
                      mod_settings_get()->auto_theme,
                      mod_settings_get()->shake_next,
                      mod_settings_get()->key_beep,
                      mod_settings_get()->audio_out);

    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, json, pos);
}

static esp_err_t http_files(httpd_req_t *req)
{
    char dir[16] = "music";
    char *json = malloc(4096);
    mod_file_t *files = malloc(sizeof(mod_file_t) * 16);
    int count = 0;

    if (mod_usb_active())
    {
        free(json);
        free(files);
        return http_reply_usb_busy(req);
    }

    if (json == NULL || files == NULL)
    {
        free(json);
        free(files);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "nomem");
    }

    query_get(req, "dir", dir, sizeof(dir));

    if (strcmp(dir, "record") == 0)
    {
        count = mod_storage_scan_record(files, 16);
    }
    else if (strcmp(dir, "picture") == 0)
    {
        count = mod_storage_scan_picture(files, 16);
    }
    else if (strcmp(dir, "photo") == 0)
    {
        count = mod_storage_scan_photo(files, 16);
    }
    else
    {
        count = mod_storage_scan_music(files, 16);
    }

    int pos = 0;
    pos = buf_appendf(json, 4096, pos, "{\"files\":[");

    for (int i = 0; i < count; i++)
    {
        pos = buf_appendf(json, 4096, pos, "%s{\"name\":%.60s,\"size\":%lu}",
                          i ? "," : "", files[i].name, (unsigned long)files[i].size);
    }

    pos = buf_appendf(json, 4096, pos, "]}");

    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, json, pos);

    free(json);
    free(files);
    return ESP_OK;
}

static esp_err_t http_api(httpd_req_t *req)
{
    char cmd[16] = {0};

    if (!query_get(req, "cmd", cmd, sizeof(cmd)))
    {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "cmd");
    }

    if (strcmp(cmd, "pp") == 0)          mod_ui_remote(MOD_UI_RC_PLAY_PAUSE);
    else if (strcmp(cmd, "next") == 0)   mod_ui_remote(MOD_UI_RC_NEXT);
    else if (strcmp(cmd, "prev") == 0)   mod_ui_remote(MOD_UI_RC_PREV);
    else if (strcmp(cmd, "vol+") == 0)   mod_ui_remote(MOD_UI_RC_VOL_UP);
    else if (strcmp(cmd, "vol-") == 0)   mod_ui_remote(MOD_UI_RC_VOL_DOWN);
    else if (strcmp(cmd, "rec") == 0)    mod_ui_remote(MOD_UI_RC_REC_TOGGLE);

    return httpd_resp_sendstr(req, "OK");
}

static esp_err_t http_play(httpd_req_t *req)
{
    char name[MOD_FILE_NAME_LEN] = {0};

    if (mod_usb_active())
    {
        return http_reply_usb_busy(req);
    }

    if (!query_get(req, "f", name, sizeof(name)) || !name_ok(name))
    {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "f");
    }

    mod_ui_remote_play(name);
    return httpd_resp_sendstr(req, "OK");
}

static esp_err_t http_delete(httpd_req_t *req)
{
    char dir[16] = {0};
    char name[MOD_FILE_NAME_LEN] = {0};
    char path[MOD_FILE_PATH_LEN] = {0};

    query_get(req, "dir", dir, sizeof(dir));
    query_get(req, "f", name, sizeof(name));

    if (mod_usb_active())
    {
        return http_reply_usb_busy(req);
    }

    if (!build_path(dir, name, path, sizeof(path)))
    {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "path");
    }

    return mod_storage_delete(path) ? httpd_resp_sendstr(req, "OK")
                                    : httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "delete");
}

static esp_err_t http_download(httpd_req_t *req)
{
    char dir[16] = {0};
    char name[MOD_FILE_NAME_LEN] = {0};
    char path[MOD_FILE_PATH_LEN] = {0};
    FIL file;
    FILINFO info;
    uint8_t *buf = NULL;
    esp_err_t result = ESP_OK;

    query_get(req, "dir", dir, sizeof(dir));
    query_get(req, "f", name, sizeof(name));

    if (mod_usb_active())
    {
        return http_reply_usb_busy(req);
    }

    if (!build_path(dir, name, path, sizeof(path)) || f_stat(path, &info) != FR_OK)
    {
        return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "not found");
    }

    if (f_open(&file, path, FA_READ) != FR_OK)
    {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "open");
    }

    buf = malloc(4096);

    if (buf == NULL)
    {
        f_close(&file);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "nomem");
    }

    httpd_resp_set_type(req, "application/octet-stream");

    while (1)
    {
        UINT br = 0;

        if (f_read(&file, buf, 4096, &br) != FR_OK || br == 0)
        {
            break;
        }

        if (httpd_resp_send_chunk(req, (const char *)buf, br) != ESP_OK)
        {
            result = ESP_FAIL;
            break;
        }
    }

    httpd_resp_send_chunk(req, NULL, 0);
    free(buf);
    f_close(&file);

    return result;
}

static esp_err_t http_upload(httpd_req_t *req)
{
    char dir[16] = {0};
    char name[MOD_FILE_NAME_LEN] = {0};
    char path[MOD_FILE_PATH_LEN] = {0};
    FIL file;
    uint8_t *buf = NULL;
    int remaining = req->content_len;
    esp_err_t result = ESP_OK;

    query_get(req, "dir", dir, sizeof(dir));
    query_get(req, "f", name, sizeof(name));

    if (mod_usb_active())
    {
        return http_reply_usb_busy(req);
    }

    if (!build_path(dir, name, path, sizeof(path)))
    {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "path");
    }

    if (f_open(&file, path, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK)
    {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "open");
    }

    buf = malloc(4096);

    if (buf == NULL)
    {
        f_close(&file);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "nomem");
    }

    while (remaining > 0)
    {
        int to_read = remaining > 4096 ? 4096 : remaining;
        int received = httpd_req_recv(req, (char *)buf, to_read);

        if (received <= 0)
        {
            if (received == HTTPD_SOCK_ERR_TIMEOUT)
            {
                continue;
            }

            result = ESP_FAIL;
            break;
        }

        UINT bw = 0;

        if (f_write(&file, buf, (UINT)received, &bw) != FR_OK || bw != (UINT)received)
        {
            result = ESP_FAIL;
            break;
        }

        remaining -= received;
    }

    f_close(&file);
    free(buf);

    if (result != ESP_OK)
    {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "upload");
    }

    return httpd_resp_sendstr(req, "上传完成");
}

static esp_err_t http_wifi(httpd_req_t *req)
{
    char body[256];
    char ssid[64] = {0};
    char pass[96] = {0};
    int total = req->content_len;
    int received = 0;

    if (total >= (int)sizeof(body))
    {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "body");
    }

    while (received < total)
    {
        int n = httpd_req_recv(req, body + received, total - received);

        if (n <= 0)
        {
            return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "recv");
        }

        received += n;
    }

    body[received] = '\0';

    char raw_ssid[96] = {0};
    char raw_pass[96] = {0};

    if (httpd_query_key_value(body, "ssid", raw_ssid, sizeof(raw_ssid)) != ESP_OK)
    {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "ssid");
    }

    httpd_query_key_value(body, "pass", raw_pass, sizeof(raw_pass));
    url_decode(raw_ssid, ssid, sizeof(ssid));
    url_decode(raw_pass, pass, sizeof(pass));

    if (ssid[0] == '\0')
    {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "empty");
    }

    wifi_save_cred(ssid, pass);
    httpd_resp_sendstr(req, "已保存，设备即将重启");

    vTaskDelay(pdMS_TO_TICKS(800));
    esp_restart();

    return ESP_OK;
}

static esp_err_t http_set(httpd_req_t *req)
{
    char key[16] = {0};
    char val[8] = {0};
    mod_settings_t *cfg = mod_settings_get();

    if (!query_get(req, "k", key, sizeof(key)))
    {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "k");
    }

    query_get(req, "v", val, sizeof(val));
    int v = atoi(val);

    if (strcmp(key, "beep") == 0)
    {
        cfg->key_beep = v ? 1 : 0;
    }
    else if (strcmp(key, "shake") == 0)
    {
        cfg->shake_next = v ? 1 : 0;
    }
    else if (strcmp(key, "auto") == 0)
    {
        cfg->auto_theme = v ? 1 : 0;
    }
    else if (strcmp(key, "theme") == 0)
    {
        cfg->theme = v ? 1 : 0;
        cfg->auto_theme = 0;
    }
    else if (strcmp(key, "mode") == 0)
    {
        if (v < 0)
        {
            v = 0;
        }

        cfg->play_mode = (uint8_t)(v % 3);
    }
    else if (strcmp(key, "out") == 0)
    {
        if (v < 0)
        {
            v = 0;
        }

        cfg->audio_out = (uint8_t)(v % 3);
        mod_audio_apply_output_route();
    }
    else if (strcmp(key, "vol") == 0)
    {
        if (v < 0)
        {
            v = 0;
        }

        if (v > 30)
        {
            v = 30;
        }

        cfg->volume = (uint8_t)v;
        mod_audio_set_volume((uint8_t)v);
    }
    else
    {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "key");
    }

    mod_settings_save();
    mod_ui_remote(MOD_UI_RC_REFRESH);

    return httpd_resp_sendstr(req, "OK");
}

static void net_start_httpd(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.max_uri_handlers = 12;
    config.stack_size = 6144;
    config.max_open_sockets = 4;
    config.lru_purge_enable = true;

    if (httpd_start(&s_httpd, &config) != ESP_OK)
    {
        ESP_LOGE(NET_TAG, "httpd start failed");
        return;
    }

    const httpd_uri_t uris[] = {
        { .uri = "/",         .method = HTTP_GET,  .handler = http_root },
        { .uri = "/status",   .method = HTTP_GET,  .handler = http_status },
        { .uri = "/files",    .method = HTTP_GET,  .handler = http_files },
        { .uri = "/api",      .method = HTTP_GET,  .handler = http_api },
        { .uri = "/set",      .method = HTTP_GET,  .handler = http_set },
        { .uri = "/play",     .method = HTTP_GET,  .handler = http_play },
        { .uri = "/delete",   .method = HTTP_GET,  .handler = http_delete },
        { .uri = "/download", .method = HTTP_GET,  .handler = http_download },
        { .uri = "/upload",   .method = HTTP_POST, .handler = http_upload },
        { .uri = "/wifi",     .method = HTTP_POST, .handler = http_wifi },
    };

    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++)
    {
        httpd_register_uri_handler(s_httpd, &uris[i]);
    }

    ESP_LOGI(NET_TAG, "http server started on %s", s_ip);
}

void mod_net_init(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    esp_netif_create_default_wifi_sta();
    esp_netif_create_default_wifi_ap();

    net_set_timezone();

    if (wifi_start())
    {
        net_start_httpd();
    }
    else
    {
        ESP_LOGE(NET_TAG, "wifi unavailable, web server disabled");
    }
}

bool mod_net_sta_connected(void)
{
    return s_sta_connected;
}

const char *mod_net_ip(void)
{
    return s_ip;
}

const char *mod_net_ap_ssid(void)
{
    return AP_SSID;
}
