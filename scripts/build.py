#!/usr/bin/env python3

import os
import sys
import argparse
import subprocess
import shutil
from pathlib import Path

# DEBUG under build
# RELEASE under build_release

# Get the project root directory (assuming scripts folder is directly under root)
PROJECT_ROOT = Path(__file__).resolve().parent.parent

def run_command(cmd, cwd=None, show_output=False):
    """
    Run a command with configurable output display
    
    Args:
        cmd: Command to execute as list
        cwd: Working directory for command execution
        show_output: If True, shows all command output, otherwise only errors
        
    Returns:
        bool: True if command executed successfully, False otherwise
    """
    process = subprocess.Popen(
        cmd, 
        stdout=subprocess.PIPE, 
        stderr=subprocess.PIPE,
        text=True,
        cwd=cwd
    )
    stdout, stderr = process.communicate()
    
    if process.returncode != 0:
        print(f"Error executing command: {' '.join(cmd)}")
        print(stderr)
        return False
    
    if show_output and stdout.strip():
        print(stdout)
    
    if stderr.strip():
        print(stderr)
    
    return True

def clean_builds():
    """
    Remove all build directories and their contents
    
    Returns:
        bool: True if all directories were cleaned successfully, False otherwise
    """
    import time
    import os
    
    success = True
    build_dirs = [d for d in PROJECT_ROOT.iterdir() if d.is_dir() and d.name.startswith("build")]
    
    if not build_dirs:
        print("No build directories found to clean")
        return True
    
    for build_dir in build_dirs:
        max_retries = 3
        for attempt in range(max_retries):
            try:
                print(f"Removing {build_dir} (attempt {attempt+1}/{max_retries})")
                if os.path.exists(build_dir):
                    shutil.rmtree(build_dir, ignore_errors=False)
                
                # Verify the directory was actually removed
                if not os.path.exists(build_dir):
                    print(f"Successfully removed {build_dir}")
                    break
                else:
                    print(f"Directory still exists: {build_dir}")
                    time.sleep(1)  # Wait before retrying
            except Exception as e:
                print(f"Failed to remove {build_dir}: {e}")
                if attempt < max_retries - 1:
                    print("Retrying after a short delay...")
                    time.sleep(2)
                else:
                    success = False
    
    return success

def build(build_type, show_output=False):
    """
    Build the specified configuration
    
    Args:
        build_type: Type of build (Debug or Release)
        show_output: If True, shows all command output
        
    Returns:
        bool: True if build succeeded, False otherwise
    """
    if build_type == "Debug":
        build_dir = PROJECT_ROOT / "build"
    else:
        build_dir = PROJECT_ROOT / f"build_{build_type.lower()}"
    
    # Create build directory if it doesn't exist
    if not build_dir.exists():
        build_dir.mkdir(parents=True)
        
        # Run CMake for the first time
        cmake_cmd = [
            "cmake",
            "-S", str(PROJECT_ROOT),
            "-B", str(build_dir),
            f"-DCMAKE_BUILD_TYPE={build_type}"
        ]
        
        if not run_command(cmake_cmd, show_output=show_output):
            print(f"Failed to configure {build_type} build")
            return False
    
    # Build the project
    build_cmd = ["cmake", "--build", str(build_dir), "--parallel"]
    
    if not run_command(build_cmd, show_output=show_output):
        print(f"Failed to build {build_type} configuration")
        return False
        
    return True

def main():
    """
    Main function that parses arguments and controls the build process
    
    Returns:
        int: 0 if successful, 1 if any operation failed
    """
    parser = argparse.ArgumentParser(description='Build script for debug and release configurations')
    parser.add_argument('--type', choices=['debug', 'release', 'both'], default='both',
                        help='Build type: debug, release, or both (default: both)')
    parser.add_argument('--show-output', action='store_true',
                        help='Show all command output (not just errors)')
    parser.add_argument('--clean', action='store_true',
                        help='Clean all build directories before building')
    
    args = parser.parse_args()
    
    # Handle clean command if specified
    if args.clean:
        if not clean_builds():
            print("Cleaning failed")
            return 1
        return 0
    
    success = True
    
    if args.type.lower() in ['debug', 'both']:
        if not build('Debug', show_output=args.show_output):
            success = False
    
    if args.type.lower() in ['release', 'both']:
        if not build('Release', show_output=args.show_output):
            success = False
    
    return 0 if success else 1

if __name__ == "__main__":
    sys.exit(main())