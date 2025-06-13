import sys
import server_coor
import subprocess


# Get test commnad from command line arguments
command = " ".join(sys.argv[1:])
c = server_coor.Coordinator()
exc = False# Set to True if you want to use exclusive lock
# if you want to wait for the lock, use c.lock instead
server_list = ["48", "35", "36", "42", "49", "45"]
if c.trylock(server_list, is_exclusive=exc):
    try:
        # execute the command
        subprocess.run(command, shell=True, check=True, stdout=sys.stdout, stderr=sys.stderr)

    except:
        print("An error occurred during the experiments.")
    finally:
        c.unlock(server_list, is_exclusive=exc)
else:
        print("failed to acquire server_coordinator's lock")