package main

import (
	"log"
	"net"
	"os"
	"os/signal"
	"strings"
	"syscall"

	"github.com/pion/turn/v5"
)

func main() {
	if len(os.Args) != 3 {
		log.Fatal("usage: rdev-nx-lan-turn <host IPv4> <secret file>")
	}
	ip := net.ParseIP(os.Args[1]).To4()
	if ip == nil {
		log.Fatal("invalid host IPv4")
	}
	secret, err := os.ReadFile(os.Args[2])
	if err != nil {
		log.Fatal(err)
	}
	listener, err := net.Listen("tcp4", "127.0.0.1:23479")
	if err != nil {
		log.Fatal(err)
	}
	defer listener.Close()
	server, err := turn.NewServer(turn.ServerConfig{
		Realm:       "r.geofun.cn",
		AuthHandler: turn.LongTermTURNRESTAuthHandler(strings.TrimSpace(string(secret)), nil),
		ListenerConfigs: []turn.ListenerConfig{{
			Listener:              listener,
			RelayAddressGenerator: &turn.RelayAddressGeneratorStatic{RelayAddress: ip, Address: ip.String()},
			PermissionHandler: func(_ net.Addr, peer net.IP) bool {
				return ip.Equal(peer)
			},
		}},
	})
	if err != nil {
		log.Fatal(err)
	}
	defer server.Close()
	stop := make(chan os.Signal, 1)
	signal.Notify(stop, os.Interrupt, syscall.SIGTERM)
	<-stop
}
