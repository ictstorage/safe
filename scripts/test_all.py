import subprocess
import sys
import os
import time
from datetime import datetime
import argparse

#!/usr/bin/env python3

def run_test(command, timeout=None, output_to_console=False):
    """Run a test command and return success status and output"""
    print(f"\n[{datetime.now().strftime('%H:%M:%S')}] Running: {command}")
    try:
        start_time = time.time()
        output = ""
        
        if output_to_console:
            # Run with real-time console output
            process = subprocess.Popen(
                command,
                shell=True,
                text=True,
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                bufsize=1,
                universal_newlines=True
            )
            
            # Read and display output in real-time
            while True:
                line = process.stdout.readline()
                if not line and process.poll() is not None:
                    break
                if line:
                    output += line
                    print(line.rstrip())
                    sys.stdout.flush()
            
            process.wait(timeout=timeout)
            success = process.returncode == 0
        else:
            # Run with captured output (original behavior)
            process = subprocess.run(
                command,
                shell=True,
                text=True,
                capture_output=True,
                timeout=timeout
            )
            output = process.stdout + process.stderr
            success = process.returncode == 0
        
        duration = time.time() - start_time
        status = "PASSED" if success else "FAILED"
        print(f"[{status}] Completed in {duration:.2f} seconds")
        return success, output, duration
    except subprocess.TimeoutExpired:
        print(f"[TIMEOUT] Test exceeded {timeout} seconds")
        return False, f"Test timed out after {timeout} seconds", timeout
    except Exception as e:
        print(f"[ERROR] {str(e)}")
        return False, str(e), 0

def main():
    parser = argparse.ArgumentParser(description="Run multiple tests in sequence")
    parser.add_argument("-t", "--timeout", type=int, help="Timeout for each test in seconds")
    parser.add_argument("--tests", type=str, nargs="+", help="Custom test commands to run")
    args = parser.parse_args()
    
    # Default test list
    tests = args.tests or [
        "./build/test/mm/localmm_test -c 25GiB -t 8 --local_mm",
        # Add more tests here
    ]
    
    results = []
    total_start = time.time()
    
    print(f"=== Starting test sequence with {len(tests)} tests ===")
    
    for i, test_cmd in enumerate(tests, 1):
        print(f"\n[{i}/{len(tests)}] Test: {test_cmd}")
        success, output, duration = run_test(test_cmd, args.timeout, True)

        results.append({
            "cmd": test_cmd,
            "success": success,
            "duration": duration
        })
        
        if not success:
            print("--- Last 500 characters of output: ---")
            print(output[-500:] if len(output) > 500 else output)
            print("---")
    
    # Print summary
    passed = sum(1 for r in results if r["success"])
    total_duration = time.time() - total_start
    
    print("\n=== Test Summary ===")
    print(f"Passed: {passed}/{len(tests)}")
    print(f"Total time: {total_duration:.2f} seconds")
    
    if passed < len(tests):
        print("\nFailed tests:")
        for i, result in enumerate(results):
            if not result["success"]:
                print(f"  - {result['cmd']}")
        return 1
    
    return 0

if __name__ == "__main__":
    sys.exit(main())