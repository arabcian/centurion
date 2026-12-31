#!/usr/bin/env python3
"""Run production directory-incarnation and runtime gate on a real fake sysfs tree."""
from native_runner import run

code=r'''
#include "deviceidentity.h"
#include <cassert>
#include <iostream>
#include <fstream>
using namespace deviceidentity;
namespace fs=std::filesystem;
int main(int argc,char **argv) {
    assert(argc==2);
    fs::path root=argv[1], devices=root/"devices", aliases=root/"aliases";
    fs::create_directories(devices/"bridge"/"endpoint");fs::create_directories(aliases);
    fs::create_directories(root/"devices-other");
    auto alias=aliases/"0000:01:00.0", node=devices/"bridge"/"endpoint";
    fs::create_directory_symlink(node,alias);
    auto before=capture(devices,alias);assert(before && before->path=="bridge/endpoint");
    std::ofstream(node/"vendor")<<"0x10de";assert(capture(devices,alias)==before);
    fs::rename(node,devices/"detached");assert(!capture(devices,alias));
    fs::create_directory(node);auto after=capture(devices,alias);assert(after && after!=before);
    fs::create_directory_symlink(node,aliases/"duplicate");assert(capture(devices,aliases/"duplicate")==after);
    fs::create_directory_symlink(root/"devices-other",aliases/"escape");assert(!capture(devices,aliases/"escape"));
    fs::create_directory_symlink(aliases/"cycle2",aliases/"cycle1");fs::create_directory_symlink(aliases/"cycle1",aliases/"cycle2");
    assert(!capture(devices,aliases/"cycle1"));assert(!capture(devices,devices));assert(!capture(devices,node/"absent"));
    assert(mayReadLink("active"));for(auto value:{"", "suspended", "suspending", "resuming", "unsupported", "Active", "active\n"}) assert(!mayReadLink(value));
    std::cout<<"PASS: sysfs incarnation, detached/replaced/duplicate aliases, boundary escape, cycles, runtime gate\n";
}
'''
run(code)
