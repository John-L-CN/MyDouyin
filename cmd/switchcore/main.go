// Command switchcore runs MyDouyin's headless core as a standalone server: the
// same core the Android TV app links in as libmydouyin_core.so, here listening
// on a socket a Nintendo Switch (or any other player) can reach.
//
// The Switch homebrew client in switch/ has no Go runtime to link the core
// into, so the core runs next to it: on the same Switch under switchroot
// Linux, or on any machine on the LAN. Both the API and the media proxy
// advertise LAN URLs, and the token is fixed by -token so the client can keep
// it in its config.
//
//	go build -o switchcore ./cmd/switchcore
//	./switchcore -bind 0.0.0.0 -token SECRET -data ./core-data
package main

import (
	"encoding/json"
	"flag"
	"fmt"
	"log"
	"os"
	"os/signal"
	"path/filepath"
	"syscall"

	"douyin/internal/core"
)

func main() {
	var (
		dataDir  = flag.String("data", "", "数据目录（默认 ./switch-core-data）")
		cacheDir = flag.String("cache", "", "缓存目录（默认 <data>/cache）")
		bind     = flag.String("bind", "0.0.0.0", `API 监听地址；"" 仅本机，0.0.0.0 供局域网`)
		port     = flag.Int("port", 0, "API 端口；0 由系统分配")
		token    = flag.String("token", "", "API 令牌；留空则每次启动随机生成并在 info 中返回")
		remoteW  = flag.Bool("remote-web", false, "同时开启手机遥控网页")
		remoteP  = flag.Int("remote-port", 0, "遥控网页端口；0 由系统分配")
		infoFile = flag.String("info", "", "把启动信息写入该 JSON 文件，供客户端读取")
	)
	flag.Parse()

	if *dataDir == "" {
		*dataDir = "switch-core-data"
	}
	if *cacheDir == "" {
		*cacheDir = filepath.Join(*dataDir, "cache")
	}
	abs, err := filepath.Abs(*dataDir)
	if err == nil {
		*dataDir = abs
	}
	absCache, err := filepath.Abs(*cacheDir)
	if err == nil {
		*cacheDir = absCache
	}

	cfg := core.Config{
		DeviceID:        "switchcore",
		DeviceName:      "MyDouyin Switch Core",
		AppVersion:      "switch-1",
		BindAddr:        *bind,
		APIPort:         *port,
		Token:           *token,
		EnableRemoteWeb: *remoteW,
		RemotePort:      *remoteP,
	}
	c, err := core.Start(*dataDir, *cacheDir, cfg)
	if err != nil {
		log.Fatalf("switchcore: %v", err)
	}
	info := c.Info()
	out, _ := json.MarshalIndent(info, "", "  ")
	fmt.Println(string(out))
	if *infoFile != "" {
		if err := os.WriteFile(*infoFile, out, 0o600); err != nil {
			log.Printf("switchcore: 写入 %s: %v", *infoFile, err)
		}
	}

	sig := make(chan os.Signal, 1)
	signal.Notify(sig, os.Interrupt, syscall.SIGTERM)
	s := <-sig
	log.Printf("switchcore: 收到 %v，正在停止", s)
	c.Stop()
}
