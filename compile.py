import subprocess

# just build bro
subprocess.run("clang -O2 main.c -o dogefs", shell=True)
