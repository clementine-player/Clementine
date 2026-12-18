# TLS capability probe: a Qt TLS server with refserver.sh's ports. Not part of Clementine.
cmake_minimum_required(VERSION 3.16)
project(qtlsprobe CXX)
set(CMAKE_CXX_STANDARD 17)
find_package(Qt6 REQUIRED COMPONENTS Core Network)
add_executable(qtlsprobe qtlsprobe.cpp)
target_link_libraries(qtlsprobe Qt6::Core Qt6::Network)
# Keys QSslKey can't parse (Ed25519, ML-DSA) are loaded with OpenSSL and passed as opaque handles.
# This must be the OpenSSL that Qt's TLS backend loads at run time.
find_package(OpenSSL)
if(OpenSSL_FOUND)
  target_compile_definitions(qtlsprobe PRIVATE TLSPROBE_OPENSSL)
  target_link_libraries(qtlsprobe OpenSSL::Crypto)
endif()
add_executable(pskproxy pskproxy.cpp)
target_link_libraries(pskproxy Qt6::Core Qt6::Network)
