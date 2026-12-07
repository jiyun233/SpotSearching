#ifndef SPOT_COMMON_STATUS_H
#define SPOT_COMMON_STATUS_H

#ifdef __cplusplus
extern "C" {
#endif

/*
 * 错误码是 core 与 C++ 层之间唯一的失败表达方式。
 * 约束：
 *   - core 不抛异常、不返回 C++ 类型、不保存任何用户可见文案；
 *   - 每个错误码由 UI 资源层负责本地化（见 docs/architecture/boundaries.md）。
 */
typedef enum spot_status {
    SPOT_OK = 0,
    SPOT_ERR_INVALID_ARGUMENT = 1,
    SPOT_ERR_OUT_OF_MEMORY = 2,
    SPOT_ERR_NOT_FOUND = 3,
    SPOT_ERR_ALREADY_EXISTS = 4,
    SPOT_ERR_BUFFER_TOO_SMALL = 5,
    SPOT_ERR_IO = 6,
    SPOT_ERR_PARSE = 7,
    SPOT_ERR_CANCELLED = 8,
    SPOT_ERR_UNSUPPORTED = 9,
    SPOT_ERR_INTERNAL = 10
} spot_status;

/* 稳定的英文机器名，仅用于日志与测试断言，不得直接展示给用户。 */
const char* spot_status_name(spot_status status);

/* 1 表示成功。 */
int spot_status_ok(spot_status status);

#ifdef __cplusplus
}
#endif

#endif /* SPOT_COMMON_STATUS_H */
