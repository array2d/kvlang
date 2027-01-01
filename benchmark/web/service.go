package main

import (
	"fmt"
	"io"
	"log"
	"net"
	"net/http"
	"runtime"
	"runtime/debug"
	"strings"
)

func handle(response http.ResponseWriter, request *http.Request) {
	data, err := io.ReadAll(request.Body)
	if err != nil {
		http.Error(response, "bad request", http.StatusBadRequest)
		return
	}
	path, _, _ := strings.Cut(request.RequestURI, "?")
	response.Header().Set("Content-Type", "text/plain")
	switch path {
	case "/health":
		if request.Method == http.MethodGet || request.Method == http.MethodHead {
			io.WriteString(response, "ok")
			return
		}
		response.Header().Set("Allow", "GET, HEAD")
	case "/echo":
		if request.Method == http.MethodPost {
			response.Header().Set("Content-Type", "application/octet-stream")
			response.Write(data)
			return
		}
		response.Header().Set("Allow", "POST")
	default:
		response.WriteHeader(http.StatusNotFound)
		io.WriteString(response, "not found")
		return
	}
	response.WriteHeader(http.StatusMethodNotAllowed)
	io.WriteString(response, "method not allowed")
}

func main() {
	runtime.GOMAXPROCS(1)
	debug.SetMaxThreads(8)
	listener, err := net.Listen("tcp4", "127.0.0.1:0")
	if err != nil {
		log.Fatal(err)
	}
	address := listener.Addr().(*net.TCPAddr)
	fmt.Println(address.IP, address.Port)
	log.Fatal(http.Serve(listener, http.HandlerFunc(handle)))
}
