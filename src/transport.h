/*
 * Copyright 2026 cardputer-ops contributors
 * Licensed under the Apache License, Version 2.0 (the "License");
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "ssh_engine.h"

// 统一终端字节流传输抽象（供 SSH 与 USB Serial Console 复用终端 UI/日志逻辑）
class ITransport {
public:
    virtual ~ITransport() = default;
    virtual bool begin() = 0;
    virtual void end() = 0;
    virtual bool connected() = 0;
    virtual size_t available() = 0;
    virtual size_t read(uint8_t* buf, size_t max_len) = 0;
    virtual size_t write(const uint8_t* buf, size_t len) = 0;
    virtual bool sendBreak(uint16_t ms) {
        (void)ms;
        return false;
    }
    virtual const char* name() const = 0;
};

// SshEngine 的轻量 ITransport 适配器
class SshTransport : public ITransport {
public:
    explicit SshTransport(SshEngine& engine) : engine_(engine) {}

    bool begin() override { return connected(); }
    void end() override { engine_.disconnect(); }
    bool connected() override { return engine_.state() == SshEngine::State::CONNECTED; }
    size_t available() override { return 0; }
    size_t read(uint8_t* buf, size_t max_len) override { return engine_.readRx(buf, max_len); }
    size_t write(const uint8_t* buf, size_t len) override { return engine_.writeTx(buf, len); }
    const char* name() const override { return "ssh"; }

private:
    SshEngine& engine_;
};
