import subprocess
subprocess.run("clang -O2 main.c -o dogefs", shell=True, check=True)
