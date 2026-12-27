#ifndef NETWORK_H
#define NETWORK_H

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化网络连接并启动 OneNET MQTT 客户端
 *
 * 包含 ESP-NETIF、默认事件循环、Wi-Fi/以太网连接和 MQTT 初始化。
 * 调用前需要完成 NVS 初始化。
 */
void network_start(void);

/**
 * @brief 按 OneNET 物模型格式上传温湿度
 *
 * MQTT 未连接时跳过本次上传；QoS、主题和数据格式与原工程保持一致。
 */
void network_upload_dht_data(float temperature, float humidity);

#ifdef __cplusplus
}
#endif

#endif /* NETWORK_H */
