#include "mod_ble.h"
#include "mod_ui.h"
#include "mod_audio.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/ble_store.h"
#include "host/util/util.h"
#include "host/ble_hs_mbuf.h"
#include "os/os_mbuf.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#include "esp_log.h"

/* IDF 的 NimBLE 公共头里没有这个函数的原型（示例里都是手写声明） */
void ble_store_config_init(void);

#define BLE_TAG         "mod_ble"
#define BLE_NAME        "ESP32S3-MusicBox"

static uint16_t s_conn_handle = 0;
static uint16_t s_tx_handle = 0;
static volatile bool s_connected = false;

static const ble_uuid128_t s_svc_uuid =
    BLE_UUID128_INIT(0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0,
                     0x93, 0xf3, 0xa3, 0xb5, 0x01, 0x00, 0x40, 0x6e);

static const ble_uuid128_t s_rx_uuid =
    BLE_UUID128_INIT(0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0,
                     0x93, 0xf3, 0xa3, 0xb5, 0x02, 0x00, 0x40, 0x6e);

static const ble_uuid128_t s_tx_uuid =
    BLE_UUID128_INIT(0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0,
                     0x93, 0xf3, 0xa3, 0xb5, 0x03, 0x00, 0x40, 0x6e);

static int ble_gap_event_cb(struct ble_gap_event *event, void *arg);

static void ble_notify(const char *text)
{
    if (!s_connected || s_tx_handle == 0)
    {
        return;
    }

    struct os_mbuf *om = ble_hs_mbuf_from_flat(text, strlen(text));

    if (om != NULL)
    {
        ble_gatts_notify_custom(s_conn_handle, s_tx_handle, om);
    }
}

static void ble_handle_command(const char *cmd)
{
    ESP_LOGI(BLE_TAG, "cmd: %s", cmd);

    if (strcmp(cmd, "pp") == 0 || strcmp(cmd, "play") == 0)
    {
        mod_ui_remote(MOD_UI_RC_PLAY_PAUSE);
        ble_notify("OK play/pause");
    }
    else if (strcmp(cmd, "next") == 0)
    {
        mod_ui_remote(MOD_UI_RC_NEXT);
        ble_notify("OK next");
    }
    else if (strcmp(cmd, "prev") == 0)
    {
        mod_ui_remote(MOD_UI_RC_PREV);
        ble_notify("OK prev");
    }
    else if (strcmp(cmd, "vol+") == 0)
    {
        mod_ui_remote(MOD_UI_RC_VOL_UP);
        ble_notify("OK vol+");
    }
    else if (strcmp(cmd, "vol-") == 0)
    {
        mod_ui_remote(MOD_UI_RC_VOL_DOWN);
        ble_notify("OK vol-");
    }
    else if (strcmp(cmd, "rec") == 0)
    {
        mod_ui_remote(MOD_UI_RC_REC_TOGGLE);
        ble_notify("OK rec");
    }
    else if (strcmp(cmd, "status") == 0)
    {
        char buf[96];
        const char *state = "idle";

        switch (mod_audio_state())
        {
            case MOD_AUDIO_PLAYING:   state = "playing"; break;
            case MOD_AUDIO_PAUSED:    state = "paused"; break;
            case MOD_AUDIO_RECORDING: state = "recording"; break;
            default:                  state = "idle"; break;
        }

        snprintf(buf, sizeof(buf), "state=%s vol=%d", state, mod_audio_volume());
        ble_notify(buf);
    }
    else
    {
        ble_notify("ERR unknown command");
    }
}

static int ble_rx_access(uint16_t conn_handle, uint16_t attr_handle,
                         struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    char cmd[40];
    uint16_t len = OS_MBUF_PKTLEN(ctxt->om);

    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR)
    {
        return BLE_ATT_ERR_UNLIKELY;
    }

    if (len >= sizeof(cmd))
    {
        len = sizeof(cmd) - 1;
    }

    if (ble_hs_mbuf_to_flat(ctxt->om, cmd, len, &len) != 0)
    {
        return BLE_ATT_ERR_UNLIKELY;
    }

    cmd[len] = '\0';

    /* 去掉末尾的 \r\n 和空格 */
    while (len > 0 && (cmd[len - 1] == '\r' || cmd[len - 1] == '\n' || cmd[len - 1] == ' '))
    {
        cmd[--len] = '\0';
    }

    ble_handle_command(cmd);

    return 0;
}

static int ble_tx_access(uint16_t conn_handle, uint16_t attr_handle,
                         struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn_handle;
    (void)attr_handle;
    (void)arg;

    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR)
    {
        return 0;
    }

    return BLE_ATT_ERR_UNLIKELY;
}

static const struct ble_gatt_svc_def s_gatt_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &s_svc_uuid.u,
        .characteristics = (struct ble_gatt_chr_def[]) {
            {
                .uuid = &s_rx_uuid.u,
                .access_cb = ble_rx_access,
                .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP,
            },
            {
                .uuid = &s_tx_uuid.u,
                .access_cb = ble_tx_access,
                .flags = BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_READ,
                .val_handle = &s_tx_handle,
            },
            { 0 },
        },
    },
    { 0 },
};

static void ble_advertise(void)
{
    struct ble_hs_adv_fields fields;
    struct ble_gap_adv_params adv_params;
    uint8_t own_addr_type;
    int rc;

    rc = ble_hs_id_infer_auto(0, &own_addr_type);

    if (rc != 0)
    {
        ESP_LOGE(BLE_TAG, "infer addr failed: %d", rc);
        return;
    }

    memset(&fields, 0, sizeof(fields));
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.name = (uint8_t *)BLE_NAME;
    fields.name_len = strlen(BLE_NAME);
    fields.name_is_complete = 1;

    rc = ble_gap_adv_set_fields(&fields);

    if (rc != 0)
    {
        ESP_LOGE(BLE_TAG, "set adv fields failed: %d", rc);
        return;
    }

    memset(&adv_params, 0, sizeof(adv_params));
    adv_params.conn_mode = BLE_GAP_CONN_MODE_UND;
    adv_params.disc_mode = BLE_GAP_DISC_MODE_GEN;

    rc = ble_gap_adv_start(own_addr_type, NULL, BLE_HS_FOREVER,
                           &adv_params, ble_gap_event_cb, NULL);

    if (rc != 0)
    {
        ESP_LOGW(BLE_TAG, "adv start failed: %d", rc);
    }
}

static int ble_gap_event_cb(struct ble_gap_event *event, void *arg)
{
    switch (event->type)
    {
        case BLE_GAP_EVENT_CONNECT:
            if (event->connect.status == 0)
            {
                s_conn_handle = event->connect.conn_handle;
                s_connected = true;
                ESP_LOGI(BLE_TAG, "client connected");
            }
            else
            {
                ble_advertise();
            }
            break;

        case BLE_GAP_EVENT_DISCONNECT:
            s_connected = false;
            s_conn_handle = 0;
            ESP_LOGI(BLE_TAG, "client disconnected");
            ble_advertise();
            break;

        case BLE_GAP_EVENT_ADV_COMPLETE:
            ble_advertise();
            break;

        case BLE_GAP_EVENT_ENC_CHANGE:
            ESP_LOGI(BLE_TAG, "encryption change, status=%d", event->enc_change.status);
            break;

        case BLE_GAP_EVENT_REPEAT_PAIRING:
        {
            /* 手机端删掉旧绑定后重新配对时会走到这里：删掉旧密钥再让对方重试 */
            struct ble_gap_conn_desc desc;

            if (ble_gap_conn_find(event->repeat_pairing.conn_handle, &desc) == 0)
            {
                ble_store_util_delete_peer(&desc.peer_id_addr);
            }

            return BLE_GAP_REPEAT_PAIRING_RETRY;
        }

        case BLE_GAP_EVENT_MTU:
            ESP_LOGI(BLE_TAG, "mtu update: %d", event->mtu.value);
            break;

        default:
            break;
    }

    return 0;
}

static void ble_on_sync(void)
{
    ble_hs_util_ensure_addr(0);
    ble_advertise();
}

static void ble_on_reset(int reason)
{
    ESP_LOGW(BLE_TAG, "host reset: %d", reason);
}

static void ble_host_task(void *param)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

void mod_ble_init(void)
{
    esp_err_t ret = nimble_port_init();

    if (ret != ESP_OK)
    {
        ESP_LOGE(BLE_TAG, "nimble init failed: %d", ret);
        return;
    }

    ble_svc_gap_init();
    ble_svc_gatt_init();

    int rc = ble_gatts_count_cfg(s_gatt_svcs);

    if (rc != 0)
    {
        ESP_LOGE(BLE_TAG, "count_cfg failed: %d", rc);
        return;
    }

    rc = ble_gatts_add_svcs(s_gatt_svcs);

    if (rc != 0)
    {
        ESP_LOGE(BLE_TAG, "add_svcs failed: %d", rc);
        return;
    }

    ble_svc_gap_device_name_set(BLE_NAME);

    /* 安全/配对配置：Just Works + 绑定，密钥存到 NVS。
     * 不配置这些时手机从系统设置里配对会直接失败（NimBLE 没有密钥存储） */
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_NO_IO;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 0;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;

    ble_hs_cfg.sync_cb = ble_on_sync;
    ble_hs_cfg.reset_cb = ble_on_reset;

    ble_store_config_init();

    nimble_port_freertos_init(ble_host_task);

    ESP_LOGI(BLE_TAG, "ble started: %s", BLE_NAME);
}

bool mod_ble_connected(void)
{
    return s_connected;
}

const char *mod_ble_name(void)
{
    return BLE_NAME;
}
