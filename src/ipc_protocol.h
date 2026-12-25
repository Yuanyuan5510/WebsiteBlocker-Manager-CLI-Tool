#pragma once

// M2 运行时 IPC 协议（宿主与模块共用，模块作者可见）
//
// 管道名：\\.\pipe\WebsiteBlocker\<模块名>\<sessionGuid>
// 宿主启动模块时通过命令行参数 --pipe=<完整管道名> 传入，模块用 CreateFileW 连接。
//
// 帧格式（小端）：
//   struct FrameHeader { uint32_t length; uint8_t type; }   // length 为 payload 字节数，不含帧头
//   payload 紧跟帧头
//
// payload 均为 UTF-8 JSON 文本：
//   请求 0x01：{"id":"<uuid>","method":"<string>","params":{...}}
//   响应 0x02：{"id":"<uuid>","ok":true,"result":{...}}
//              {"id":"<uuid>","ok":false,"error":{"code":<int>,"message":"..."}}
//   事件 0x03：{"event":"<string>","data":{...}}          （模块 → 宿主主动上报）
//   心跳 0x04：宿主每 15 秒发送，模块须回 0x04；30 秒无心跳视为挂起
//   关闭 0x05：{"timeoutMs":5000}                          （宿主 → 模块，要求优雅退出）
//
// 请求 ID 放在 payload 中（不占帧头），响应必须原样带回同一个 id。

#include <cstddef>
#include <cstdint>

namespace wbm {
namespace ipc {

// 帧类型
constexpr uint8_t kFrameRequest = 0x01;
constexpr uint8_t kFrameResponse = 0x02;
constexpr uint8_t kFrameEvent = 0x03;
constexpr uint8_t kFrameHeartbeat = 0x04;
constexpr uint8_t kFrameShutdown = 0x05;

#pragma pack(push, 1)
struct FrameHeader {
    uint32_t length;  // payload 长度，不含帧头
    uint8_t type;
};
#pragma pack(pop)

constexpr size_t kFrameHeaderSize = sizeof(FrameHeader);
constexpr uint32_t kMaxFrameLength = 8u << 20;  // 8 MiB，超限直接断开

// 时序常量（§7 模块作者契约）
constexpr unsigned kHandshakeTimeoutMs = 10000;   // 管道握手超时
constexpr unsigned kHeartbeatIntervalMs = 15000;  // 宿主动心跳间隔
constexpr unsigned kHeartbeatTimeoutMs = 30000;   // 无心跳判挂起
constexpr unsigned kShutdownGraceMs = 5000;       // 优雅停止等待

// 错误码
constexpr int kErrorLaunch = 5001;  // Job / 进程启动失败
constexpr int kErrorIpc = 5002;     // 握手 / 帧 / 管道 / 心跳异常
constexpr int kErrorCrash = 5003;   // 模块异常退出（含退出码）

} // namespace ipc
} // namespace wbm
