#pragma once
/**
 * @file video_plan.hpp
 * @brief 从 device.json 的 video 段生成运行计划，并做启动前校验。
 * @note 只读 /video 段；不改动 device.json 的其它语义，也不接管全局配置 owner 的文件。
 *       cameras[] 的字段名与 config.cpp 同名同义，T03 只多认 label/position/source/gop。
 *       摄像头参数未定案，因此任何缺项都必须报错，不许落回"猜一个默认值"。
 */
#include <cstdint>
#include <string>
#include <vector>

#include "km3/result.hpp"
#include "km3/video/video_types.hpp"

namespace km3::video {

// 解析并校验；语法/取值错误返回 EInvalidConfig，磁盘读取失败返回 ENotFound。
Result<VideoPlan> LoadVideoPlanText(const std::string& json_text);
Result<VideoPlan> LoadVideoPlanFile(const std::string& path);

// 校验计划本身（不含文件系统）。返回第一个违反项。
Status ValidateVideoPlan(const VideoPlan& plan);

}  // namespace km3::video
