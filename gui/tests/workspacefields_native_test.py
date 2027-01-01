#!/usr/bin/env python3
"""Real workspace validators, independent of Qt."""
from native_runner import run

code=r'''
#include "workspacefields.h"
#include <cassert>
#include <climits>
#include <iostream>
#include <numeric>
#include <random>
using namespace workspacefields;
int main() {
    assert(permutation({2,0,1},3)); assert(!permutation({2,2,1},3)); assert(!permutation({0,1,3},3));
    assert(!permutation({},0)); assert(!permutation({},INT_MAX));
    assert(widths({100,200},2,20)); assert(!widths({19,200},2,20)); assert(!widths({100,4001},2,20));
    assert(split({100,100},2)); assert(!split({0,100},2)); assert(!split({INT_MAX,100},2));
    std::mt19937 rng(1234);
    for(int i=0;i<100000;++i) {
        int n=2+int(rng()%127); std::vector<int> order(n); std::iota(order.begin(),order.end(),0);
        std::shuffle(order.begin(),order.end(),rng); assert(permutation(order,n));
        order[0]=order[1]; assert(!permutation(order,n));
    }
    std::cout<<"PASS: 100000 valid/duplicate permutations plus bounds fixtures\n";
}
'''
run(code)
