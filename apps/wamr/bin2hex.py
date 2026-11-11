#!/usr/bin/env python

import sys

def bin2hex(bin_file, hex_file, arg_name, indent='\t'):
    with open(bin_file, 'rb') as bf:
        content = ['0x{:02x}'.format(byte) for byte in bf.read()]

    with open(hex_file, 'wb+') as hf:
        hf.write('#include <stdint.h>\n'.encode())
        hf.write('\n'.encode())
        hf.write('uint8_t {}[] = {{\n'.format(arg_name).encode())

        for i in range(0, len(content), 16):
            line = ', '.join(content[i:i + 16])
            hf.write('{}{},\n'.format(indent, line).encode())

        hf.write('};\n'.encode())
        hf.write('\n'.encode())
        hf.write('uint32_t {}_size = sizeof({});\n'.format(arg_name, arg_name).encode())

if __name__ == "__main__":
    bin2hex(sys.argv[1], sys.argv[2], sys.argv[3])
