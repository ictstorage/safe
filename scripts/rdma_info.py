import subprocess
import json

def run_command(command):
    """运行系统命令并返回输出结果"""
    result = subprocess.run(command, shell=True, check=True, stdout=subprocess.PIPE, universal_newlines=True)
    return result.stdout

def parse_ibdev2netdev_output(output):
    """解析 ibdev2netdev 命令的输出"""
    devices = []
    lines = output.splitlines()
    for line in lines:
        if "Up" in line:
            parts = line.split()
            rdma_device = parts[0]
            net_device = parts[4]
            devices.append((rdma_device, net_device))
    return devices

def filter_show_gids_output(device):
    """根据 show_gids 命令输出过滤设备，并生成JSON格式输出"""
    device_info = []
    try:
        command = "show_gids"
        gids_output = run_command(command)
        lines = gids_output.splitlines()
        num_elem = len(lines[0].split())
        for line in lines:
            parts = line.split()
            if len(parts) == num_elem and "v1" in line:
                parts = line.split()
                gid_index = parts[2]
                port = parts[1]
                device_info.append({
                    "rdma_device": device[0],
                    "net_device": device[1],
                    "port": port,
                    "gid_index": gid_index,
                    "version": "v1"
                })
    except subprocess.CalledProcessError:
        return device_info

    # 再加入远端设备的ip list到device_info中
    ips = ["10.0.0.35", "10.0.0.36"]
    # 为每个设备信息添加远程IP列表
    for dev in device_info:
        dev["remote_ips"] = ips

    return device_info

def main():
    try:
        # 运行 ibdev2netdev 命令并解析输出
        ibdev2netdev_output = run_command("ibdev2netdev")
        up_devices = parse_ibdev2netdev_output(ibdev2netdev_output)
        if (len(up_devices) > 1):
            raise RuntimeError("Multiple Up Devices")
            return

        # 根据 show_gids 输出过滤设备，并生成JSON格式输出
        device_info = filter_show_gids_output(up_devices[0])

        # 打印JSON格式输出到控制台
        print(json.dumps(device_info, indent=4))

        # 将JSON格式输出写入文件
        # 如果rdma_config.json文件已经存在，将会被覆盖
        with open("rdma_config.json", "w") as f:
            json.dump(device_info, f, indent=4)

    except Exception as e:
        print(f"Error: {str(e)}")

if __name__ == "__main__":
    main()
