# 实验七 上位机

串口 <-> 网页的网关：开发板从 USART1 上报温湿度，本程序把数据挂到网页上，
手机连同一个局域网也能看。

## 文件

| 文件 | 作用 |
|---|---|
| `server.py` | 主程序：读串口、解析协议、起 HTTP 服务、处理校时 |
| `check_serial.py` | 调试小工具：只读串口打印原始行，确认板子有没有在发数据 |
| `static/index.html` | 网页（单文件，无外部依赖） |
| `requirements.txt` | 只依赖 pyserial |

## 跑起来

```bash
pip install -r requirements.txt

py server.py --list                 # 先看有哪些串口
py server.py --port COM4            # 启动，浏览器开 http://127.0.0.1:8765/
py server.py --port COM4 --demo     # 没接板子时用模拟数据，JSON 里 simulated=true
```

手机访问 `http://<电脑局域网IP>:8765/`，记得让 Windows 防火墙放行该端口。

## 协议

上行（开发板 → 电脑，每行以 `\n` 结束）：

| 报文 | 含义 |
|---|---|
| `HELLO,STM32F407ZET6,LAB7` | 上电握手 |
| `ENV,<seq>,<temp>,<humi>,OK` | 一条温湿度样本，`seq` 自增 |
| `ERR,DHT11,<status>` | 传感器读失败 |
| `ACK,<count>` | 收到一个日期字节的确认 |
| `TIME,OK` / `TIME,INVALID` | 7 字节日期包处理结果 |

下行（电脑 → 开发板）：7 个字节 `[yy, mon, day, week, hour, min, sec]`，
`week` 用 1=周一 … 7=周日。每收 1 字节回 1 条 `ACK`，7 字节收齐后回 `TIME`。

## 校时流程

1. 先发 7 个 `0xFF` 把包边界冲齐。0xFF 在每个字段都非法，设备必定回
   `TIME,INVALID`，不会把时钟写成乱七八糟的值。
2. 再发真实的 7 字节本地时间，**逐字节**等对应的 `ACK`。
3. 7 个 `ACK` 齐了再等 `TIME`，只有 `TIME,OK` 才算校时成功。

网页上的「校时」按钮只负责排队（HTTP 202），真实结果看 `/api/data`
里的 `sync.state`。

## HTTP 接口

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/` | 网页 |
| GET | `/api/data` | 状态快照 + 最近 180 个样本 |
| POST | `/api/sync` | 排队校时，202 表示已受理 |
