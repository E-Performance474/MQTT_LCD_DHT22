#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

#include "sdkconfig.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "mqtt_client.h"
#include "protocol_examples_common.h"
#include "cJSON.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "network.h"

static const char *TAG = "NETWORK";

static esp_mqtt_client_handle_t s_mqtt_client = NULL;
static volatile bool s_mqtt_connected = false;
static uint32_t s_report_id = 0;

/* OneNET 物模型主题。 */
static const char *PROPERTY_POST_TOPIC =
    "$sys/BY38iU0J7L/ESP32_S3_ESPIDF_02/thing/property/post";
static const char *PROPERTY_POST_REPLY_TOPIC =
    "$sys/BY38iU0J7L/ESP32_S3_ESPIDF_02/thing/property/post/reply";
static const char *PROPERTY_SET_TOPIC =
    "$sys/BY38iU0J7L/ESP32_S3_ESPIDF_02/thing/property/set";
static const char *PROPERTY_SET_REPLY_TOPIC =
    "$sys/BY38iU0J7L/ESP32_S3_ESPIDF_02/thing/property/set_reply";

void network_upload_dht_data(float temperature, float humidity)
{
    char json[256];
    esp_mqtt_client_handle_t client = s_mqtt_client;

    if (!s_mqtt_connected || client == NULL) {
        ESP_LOGW(TAG, "MQTT not connected, skip DHT upload");
        return;
    }

    int len = snprintf(json, sizeof(json),
        "{"
        "\"id\":\"%lu\","
        "\"version\":\"1.0\","
        "\"params\":{"
            "\"Hum\":{\"value\":%.1f},"
            "\"Tmp\":{\"value\":%.1f}"
        "}"
        "}",
        (unsigned long)++s_report_id, humidity, temperature);

    if (len <= 0 || len >= (int)sizeof(json)) {
        ESP_LOGE(TAG, "Failed to format DHT JSON");
        return;
    }

    int msg_id = esp_mqtt_client_publish(client, PROPERTY_POST_TOPIC,
                                         json, len, 1, 0);
    if (msg_id >= 0) {
        ESP_LOGI(TAG, "DHT upload queued, msg_id=%d, data=%s", msg_id, json);
    } else {
        ESP_LOGE(TAG, "Failed to queue DHT upload");
    }
}

static void handle_property_set(esp_mqtt_client_handle_t client,
                                esp_mqtt_event_handle_t event)
{
    char json[256];
    char reply[128];

    /* This simple handler accepts short, unfragmented messages only. */
    if (event->current_data_offset != 0 ||
        event->data_len != event->total_data_len ||
        event->data_len <= 0 ||
        event->data_len >= (int)sizeof(json)) {
        ESP_LOGE(TAG, "Invalid or fragmented property set message");
        return;
    }

    /* MQTT event data is not necessarily terminated by a null character. */
    memcpy(json, event->data, event->data_len);
    json[event->data_len] = '\0';

    cJSON *root = cJSON_Parse(json);
    if (root == NULL) {
        ESP_LOGE(TAG, "Failed to parse property set JSON");
        return;
    }

    cJSON *id = cJSON_GetObjectItemCaseSensitive(root, "id");
    cJSON *params = cJSON_GetObjectItemCaseSensitive(root, "params");
    if (!cJSON_IsString(id) || !cJSON_IsObject(params)) {
        ESP_LOGE(TAG, "Property set message has no valid id or params");
        cJSON_Delete(root);
        return;
    }

    cJSON *value = cJSON_GetObjectItemCaseSensitive(params, "Hum");
    if (!cJSON_IsNumber(value)) {
        ESP_LOGE(TAG, "Property set message has no numeric Hum");
        cJSON_Delete(root);
        return;
    }

    int new_value = value->valuedouble;
    ESP_LOGI(TAG, "Set Hum to %d", new_value);

    /* TODO: Apply new_value to the actual peripheral or application state here. */

    int reply_len = snprintf(reply, sizeof(reply),
                             "{\"id\":\"%s\",\"code\":200,\"msg\":\"success\"}",
                             id->valuestring);
    if (reply_len > 0 && reply_len < (int)sizeof(reply)) {
        int msg_id = esp_mqtt_client_publish(client, PROPERTY_SET_REPLY_TOPIC,
                                             reply, reply_len, 1, 0);
        ESP_LOGI(TAG, "Send property set reply, msg_id=%d, data=%s",
                 msg_id, reply);
    } else {
        ESP_LOGE(TAG, "Property set reply is too long");
    }

    cJSON_Delete(root);
}

static void log_error_if_nonzero(const char *message, int error_code)
{
    if (error_code != 0) {
        ESP_LOGE(TAG, "Last error %s: 0x%x", message, error_code);
    }
}

static void mqtt_event_handler(void *handler_args, esp_event_base_t base,
                               int32_t event_id, void *event_data)
{
    ESP_LOGD(TAG, "Event dispatched from event loop base=%s, event_id=%" PRIi32,
             base, event_id);
    esp_mqtt_event_handle_t event = event_data;
    esp_mqtt_client_handle_t client = event->client;
    int msg_id;

    switch ((esp_mqtt_event_id_t)event_id) {
    case MQTT_EVENT_CONNECTED:
        ESP_LOGI(TAG, "MQTT_EVENT_CONNECTED");
        s_mqtt_client = client;
        s_mqtt_connected = true;

        msg_id = esp_mqtt_client_subscribe_single(client, PROPERTY_POST_REPLY_TOPIC, 0);
        ESP_LOGI(TAG, "Subscribe property post reply, msg_id=%d", msg_id);

        msg_id = esp_mqtt_client_subscribe_single(client, PROPERTY_SET_TOPIC, 0);
        ESP_LOGI(TAG, "Subscribe property set, msg_id=%d", msg_id);
        break;

    case MQTT_EVENT_DISCONNECTED:
        s_mqtt_connected = false;
        s_mqtt_client = NULL;
        ESP_LOGI(TAG, "MQTT_EVENT_DISCONNECTED");
        break;

    case MQTT_EVENT_SUBSCRIBED:
        ESP_LOGI(TAG, "MQTT_EVENT_SUBSCRIBED, msg_id=%d", event->msg_id);
        break;

    case MQTT_EVENT_UNSUBSCRIBED:
        ESP_LOGI(TAG, "MQTT_EVENT_UNSUBSCRIBED, msg_id=%d", event->msg_id);
        break;

    case MQTT_EVENT_PUBLISHED:
        ESP_LOGI(TAG, "MQTT_EVENT_PUBLISHED, msg_id=%d", event->msg_id);
        break;

    case MQTT_EVENT_DATA:
        ESP_LOGI(TAG, "MQTT_EVENT_DATA");
        printf("TOPIC=%.*s\r\n", event->topic_len, event->topic);
        printf("DATA=%.*s\r\n", event->data_len, event->data);

        if (event->topic_len == (int)strlen(PROPERTY_SET_TOPIC) &&
            strncmp(event->topic, PROPERTY_SET_TOPIC, event->topic_len) == 0) {
            handle_property_set(client, event);
        }
        break;

    case MQTT_EVENT_ERROR:
        ESP_LOGI(TAG, "MQTT_EVENT_ERROR");
        if (event->error_handle->error_type == MQTT_ERROR_TYPE_TCP_TRANSPORT) {
            log_error_if_nonzero("reported from esp-tls",
                                 event->error_handle->esp_tls_last_esp_err);
            log_error_if_nonzero("reported from tls stack",
                                 event->error_handle->esp_tls_stack_err);
            log_error_if_nonzero("captured as transport's socket errno",
                                 event->error_handle->esp_transport_sock_errno);
            ESP_LOGI(TAG, "Last errno string (%s)",
                     strerror(event->error_handle->esp_transport_sock_errno));
        }
        break;

    default:
        ESP_LOGI(TAG, "Other event id:%d", event->event_id);
        break;
    }
}

static void mqtt_app_start(void)
{
    esp_mqtt_client_config_t mqtt_cfg = {
        .session.keepalive = 60,
        .broker.address.uri = "",   //your adress
        .credentials.username = "", //your username
        .credentials.client_id = "",    //your client_id
        .credentials.authentication.password =
            "", //your password
    };

#if CONFIG_BROKER_URL_FROM_STDIN
    char line[128];

    if (strcmp(mqtt_cfg.broker.address.uri, "FROM_STDIN") == 0) {
        int count = 0;
        printf("Please enter url of mqtt broker\n");
        while (count < 128) {
            int c = fgetc(stdin);
            if (c == '\n') {
                line[count] = '\0';
                break;
            } else if (c > 0 && c < 127) {
                line[count] = c;
                ++count;
            }
            vTaskDelay(10 / portTICK_PERIOD_MS);
        }
        mqtt_cfg.broker.address.uri = line;
        printf("Broker url: %s\n", line);
    } else {
        ESP_LOGE(TAG, "Configuration mismatch: wrong broker url");
        abort();
    }
#endif /* CONFIG_BROKER_URL_FROM_STDIN */

    s_mqtt_client = esp_mqtt_client_init(&mqtt_cfg);
    if (s_mqtt_client == NULL) {
        ESP_LOGE(TAG, "Failed to initialize MQTT client");
        return;
    }

    esp_mqtt_client_register_event(s_mqtt_client, ESP_EVENT_ANY_ID,
                                   mqtt_event_handler, NULL);
    esp_mqtt_client_start(s_mqtt_client);
}

void network_start(void)
{
    esp_log_level_set("mqtt_client", ESP_LOG_VERBOSE);
    esp_log_level_set("MQTT_EXAMPLE", ESP_LOG_VERBOSE);
    esp_log_level_set("TRANSPORT_BASE", ESP_LOG_VERBOSE);
    esp_log_level_set("esp-tls", ESP_LOG_VERBOSE);
    esp_log_level_set("TRANSPORT", ESP_LOG_VERBOSE);
    esp_log_level_set("outbox", ESP_LOG_VERBOSE);

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    /* 根据 menuconfig 中的配置连接 Wi-Fi 或以太网。 */
    ESP_ERROR_CHECK(example_connect());

    mqtt_app_start();
}
