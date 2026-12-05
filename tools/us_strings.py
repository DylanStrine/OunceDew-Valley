# Prints the UTF-16 strings (ldstr literals) in a .NET assembly, one per line.
import re, sys
data = open(sys.argv[1], 'rb').read()
for m in re.finditer(rb'(?:[\x20-\x7e]\x00){4,}', data):
    print(m.group().decode('utf-16le'))
