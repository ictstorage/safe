import subprocess
import json
import argparse

def run_command(command):
    """Run a system command and return the output"""
    result = subprocess.run(command, shell=True, check=True, stdout=subprocess.PIPE, universal_newlines=True)
    return result.stdout

def parse_ibdev2netdev_output(output):
    """Parse the output of the ibdev2netdev command"""
    devices = []
    lines = output.splitlines()
    for line in lines:
        if "Up" in line:
            parts = line.split()
            rdma_device = parts[0]
            net_device = parts[4]
            devices.append((rdma_device, net_device))
    return devices

def filter_show_gids_output(device, mn=False):
    """Filter devices based on show_gids command output and generate JSON format output"""
    device_info = []
    ip = ""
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
                ip = parts[4]
                device_info.append({
                    "rdma_device": device[0],
                    "net_device": device[1],
                    "port": port,
                    "gid_index": gid_index,
                    "version": "v1",
                })
    except subprocess.CalledProcessError:
        return device_info

    # Add the remote device's IP list to device_info
    ips = ["10.0.0.35", "10.0.0.36", "10.0.0.42", "10.0.0.40", "10.0.0.45", "10.0.0.48"]
    # Add a list of remote IPs to each device info
    for dev in device_info:
        dev["remote_ips"] = ips

    # Find MN ip index in ips
    if mn:
        mn_ip_index = ips.index(ip) if ip in ips else -1
        device_info.append({
            "mn_ip_index": str(mn_ip_index),
        })

    return device_info

def main():
    # Add a flag --mn to specify the command to run on MN, no need value
    parser = argparse.ArgumentParser(description="Generate RDMA configuration in JSON format.")
    parser.add_argument("--mn", action="store_true", help="Run command on MN")
    args = parser.parse_args()

    try:
        # Run the ibdev2netdev command and parse the output
        ibdev2netdev_output = run_command("ibdev2netdev")
        up_devices = parse_ibdev2netdev_output(ibdev2netdev_output)
        if (len(up_devices) > 1):
            raise RuntimeError("Multiple Up Devices")
            return

        # Filter devices based on show_gids output and generate JSON format output

        if  args.mn:
            device_info = filter_show_gids_output((up_devices[0]), True)
        else:
            # Use the first Up device if mn_id is not provided
            device_info = filter_show_gids_output(up_devices[0])

        # Print JSON format output to the console
        print(json.dumps(device_info, indent=4))

        # Write JSON format output to a file
        # If the rdma_config.json file already exists, it will be overwritten
        with open("rdma_config.json", "w") as f:
            json.dump(device_info, f, indent=4)

    except Exception as e:
        print(f"Error: {str(e)}")

if __name__ == "__main__":
    main()
