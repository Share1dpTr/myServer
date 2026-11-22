cmake_minimum_required(VERSION 3.16)
project(myServer LANGUAGES CXX)

find_package(Threads REQUIRED)

add_executable(myServer src/main.cpp)
target_compile_features(myServer PRIVATE cxx_std_20)
target_link_libraries(myServer PRIVATE Threads::Threads)

configure_file(favicon.png favicon.png COPYONLY)
