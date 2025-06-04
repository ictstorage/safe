import sys
import subprocess
import os
from remote.start_mn_nohup import kill_all_mn_runtime
import server_coor

def main():
    if len(sys.argv) != 2:
        print("Usage: python util.py <command>")
        print("Available commands: kill_all inc_lock")
        return
    command = sys.argv[1]
    if command == "inc_lock":
        c = server_coor.Coordinator()
        exc = False# Set to True if you want to use exclusive lock
        # if you want to wait for the lock, use c.lock instead
        server_list = ["48", "35", "36", "42", "49", "45"]
        if c.trylock(server_list, is_exclusive=exc):
            print("Acquired server_coordinator's lock, you can now run your experiment.")
        else:
            print("failed to acquire server_coordinator's lock")

    elif command == "kill_all":
        print("[EXP]Killing all MN runtimes...")
        kill_all_mn_runtime()
        print("[EXP]All MN runtimes killed.")
    elif command == "build":
        try:
            subprocess.run(["python3", "scripts/build.py"], check=True)
            print("[EXP]Build completed successfully.")
        except subprocess.CalledProcessError as e:
            print(f"[EXP]Build failed: {e}")


if __name__ == "__main__":
    main()