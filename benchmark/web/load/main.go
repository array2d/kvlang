package main

import (
	"bufio"
	"bytes"
	"encoding/binary"
	"flag"
	"fmt"
	"io"
	"log"
	"net"
	"net/http"
	"sort"
	"strconv"
	"sync"
	"time"
)

type session struct {
	connection net.Conn
	reader     *bufio.Reader
	message    []byte
	expected   []byte
	received   []byte
}

func connect(port int, operation string) session {
	address := net.JoinHostPort("127.0.0.1", strconv.Itoa(port))
	connection, err := net.DialTimeout("tcp4", address, 5*time.Second)
	if err != nil {
		log.Fatal(err)
	}
	client := session{connection: connection, reader: bufio.NewReader(connection)}
	switch operation {
	case "health":
		client.message = []byte("GET /health HTTP/1.1\r\nHost: " + address + "\r\n\r\n")
		client.expected = []byte("ok")
	case "echo":
		header := []byte("POST /echo HTTP/1.1\r\nHost: " + address + "\r\nContent-Type: application/octet-stream\r\nContent-Length: 1024\r\n\r\n")
		client.message = append(header, make([]byte, 1024)...)
		client.expected = client.message[len(header):]
		for index := range client.expected {
			client.expected[index] = byte(index)
		}
	default:
		log.Fatal("unknown operation")
	}
	client.received = make([]byte, len(client.expected))
	return client
}

func (client *session) exchange(identifier int) {
	if len(client.expected) == 1024 {
		binary.BigEndian.PutUint64(client.expected, uint64(identifier))
	}
	if err := client.connection.SetDeadline(time.Now().Add(10 * time.Second)); err != nil {
		log.Fatal(err)
	}
	if _, err := client.connection.Write(client.message); err != nil {
		log.Fatal(err)
	}
	response, err := http.ReadResponse(client.reader, nil)
	if err != nil {
		log.Fatal(err)
	}
	if response.StatusCode != http.StatusOK || response.ContentLength != int64(len(client.expected)) || response.Close {
		log.Fatalf("response %d: %s, length=%d close=%t", identifier, response.Status, response.ContentLength, response.Close)
	}
	if _, err = io.ReadFull(response.Body, client.received); err != nil {
		log.Fatal(err)
	}
	if err = response.Body.Close(); err != nil {
		log.Fatal(err)
	}
	if !bytes.Equal(client.received, client.expected) {
		log.Fatalf("incorrect response %d", identifier)
	}
}

func main() {
	port := flag.Int("port", 0, "loopback service port")
	operation := flag.String("operation", "", "health or echo")
	connections := flag.Int("connections", 1, "concurrent persistent connections")
	requests := flag.Int("requests", 5000, "total timed requests")
	warmup := flag.Int("warmup", 20, "untimed exchanges per connection")
	flag.Parse()
	if *port < 1 || *port > 65535 || *connections < 1 || *requests < *connections || *warmup < 1 {
		log.Fatal("invalid port, connections, requests or warmup")
	}
	latencies := make([]time.Duration, *requests)
	var ready, finished sync.WaitGroup
	ready.Add(*connections)
	finished.Add(*connections)
	start := make(chan struct{})
	sessions := make([]session, *connections)
	for worker := 0; worker < *connections; worker++ {
		go func(index int) {
			sessions[index] = connect(*port, *operation)
			client := &sessions[index]
			for round := 0; round < *warmup; round++ {
				client.exchange(-1 - round**connections - index)
			}
			ready.Done()
			<-start
			for request := index; request < *requests; request += *connections {
				begin := time.Now()
				client.exchange(request)
				latencies[request] = time.Since(begin)
			}
			finished.Done()
		}(worker)
	}
	ready.Wait()
	begin := time.Now()
	close(start)
	finished.Wait()
	elapsed := time.Since(begin)
	for _, client := range sessions {
		client.connection.Close()
	}
	sort.Slice(latencies, func(i, j int) bool { return latencies[i] < latencies[j] })
	percentile := func(percent int) float64 { return float64(latencies[(len(latencies)*percent-1)/100]) / 1000 }
	fmt.Printf("%.6f,%.2f,%.3f,%.3f,%.3f\n", elapsed.Seconds(), float64(*requests)/elapsed.Seconds(), percentile(50), percentile(95), percentile(99))
}
