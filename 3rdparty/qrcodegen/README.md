# QR Code generator library

Project Nayuki's QR Code generator, used to show the network remote's pairing
link as a QR code.

`qrcodegen.c` and `qrcodegen.h` are copied unmodified from the `c` directory
of release 1.8.0:
https://github.com/nayuki/QR-Code-generator/tree/v1.8.0/c

The C version is used rather than the C++ one because it reports errors with
its return values instead of exceptions.

It is under the MIT License, which is in the header of each file.
