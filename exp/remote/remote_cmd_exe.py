import os
import subprocess
import sys

#!/usr/bin/env python3
"""
Remote Command Execution Script

This script provides functionality to execute commands on remote servers via SSH
with two execution modes:
1. Synchronous: Wait for the command to complete and get the output
2. Asynchronous: Start the command and return immediately

"""


class RemoteCommandExecutor:
    """
    A class for executing commands on remote servers via SSH.
    
    Supports two modes of execution:
    - Synchronous: Wait for the command to complete and return the output
    - Asynchronous: Start the command and return immediately
    """
    
    def __init__(self, server, username=None):
        """
        Initialize the RemoteCommandExecutor.
        
        Args:
            server (str): The server IP address or hostname
            username (str, optional): The username for SSH connection
        """
        self.server = server
        self.username = username
    
    def _get_ssh_prefix(self):
        """
        Get the SSH command prefix based on username and server.
        
        Returns:
            str: The SSH command prefix
        """
        if self.username:
            return f"ssh {self.username}@{self.server}"
        else:
            return f"ssh {self.server}"
    
    def execute_sync(self, command):
        """
        Execute a command on the remote server and wait for completion.
        
        Args:
            command (str): The command to execute on the remote server
        
        Returns:
            tuple: (return_code, stdout, stderr)
        """
        ssh_cmd = f'{self._get_ssh_prefix()} "{command}"'
        
        # Use subprocess to capture the output
        process = subprocess.Popen(
            ssh_cmd,
            shell=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True
        )
        stdout, stderr = process.communicate()
        return_code = process.returncode
        
        return return_code, stdout, stderr
    
    def execute_async(self, command):
        """
        Execute a command on the remote server and return immediately.
        
        Args:
            command (str): The command to execute on the remote server
        
        Returns:
            int: Return code from the OS command (0 typically means success)
        """
        # Use nohup to ensure the process continues running after SSH disconnects
        modified_cmd = f'nohup {command} > /dev/null 2>&1 &'
        ssh_cmd = f'{self._get_ssh_prefix()} "{modified_cmd}"'
        print(ssh_cmd)
        
        # Use os.system as requested by the user
        return os.system(ssh_cmd)


def main():
    """
    Main function to demonstrate the usage of RemoteCommandExecutor.
    """
    if len(sys.argv) < 4:
        print("Usage: python remote_cmd_exe.py <server> <mode> <command>")
        print("  where <mode> is 'sync' or 'async'")
        print("Example:")
        print("  python remote_cmd_exe.py 192.168.1.100 sync 'ls -la'")
        print("  python remote_cmd_exe.py 192.168.1.100 async './build/safe_mnruntime'")
        return 1
    
    server = sys.argv[1]
    mode = sys.argv[2].lower()
    command = sys.argv[3]
    
    executor = RemoteCommandExecutor(server)
    
    if mode == "sync":
        print(f"Executing command synchronously: {command}")
        return_code, stdout, stderr = executor.execute_sync(command)
        print(f"\nReturn code: {return_code}")
        print(f"\nOutput:\n{stdout}")
        if stderr:
            print(f"\nErrors:\n{stderr}")
    
    elif mode == "async":
        print(f"Executing command asynchronously: {command}")
        result = executor.execute_async(command)
        print(f"Command launched with result code: {result}")
    
    else:
        print(f"Unknown mode: {mode}. Use 'sync' or 'async'")
        return 1
    
    return 0


if __name__ == "__main__":
    sys.exit(main())