// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods

// The MicroGoose benchmark suite in Go, built with TinyGo: the workloads of
// bench/goose/bench.goose, bench/c/bench.c and bench/rust, written the way
// a Go programmer would write them, with the same parameters and output
// protocol (docs/benchmarks/methodology.md).
//
// Workers are goroutines, queues are buffered channels and a worker's end
// is a sync.WaitGroup. The board files (board_*.go) give the suite the
// console, the core it runs on, the clock rate and a periodic timer
// interrupt that sends each tick's time to the ticks channel.
package main

import (
	"runtime"
	"runtime/volatile"
	"strconv"
	"sync"
	"time"
)

const (
	warmup = 2
	reps   = 15

	crcBytes   = 16384
	sortN      = 2048
	matN       = 32
	queueMsgs  = 2000
	pingRounds = 200
	spawnN     = 50
	timerTicks = 1000
	timerUS    = 1000
	clockReads = 1000
)

// The inputs of the timed workloads that are constants. They are read with
// volatile loads (opaque), so the compiler can't compute a result once for
// every repetition: the C build reads them from globals it can't see
// through, and the Rust build passes them through black_box.
var (
	mandelW, mandelH, mandelIt uint32 = 48, 32, 128
	scaleW, scaleH, scaleIt    uint32 = 64, 48, 256
)

func opaque(p *uint32) int { return int(volatile.LoadUint32(p)) }

var epoch time.Time

func nowUS() int64 { return int64(time.Since(epoch) / time.Microsecond) }

// ---- output: one protocol line at a time ----

var line = make([]byte, 0, 512)

func s(str string) { line = append(line, str...) }
func n(v int64)    { line = strconv.AppendInt(line, v, 10) }

func end() {
	line = append(line, '\n')
	write(line)
	line = line[:0]
}

// emit prints `@v name unit v...`, 20 values a line.
func emit(name, unit string, v []int64) {
	for len(v) > 0 {
		k := min(len(v), 20)
		s("@v " + name + " " + unit)
		for _, x := range v[:k] {
			s(" ")
			n(x)
		}
		end()
		v = v[k:]
	}
}

func check(name string, v int64) { s("@check " + name + " "); n(v); end() }
func meta(key string, v int64)   { s("@meta " + key + " "); n(v); end() }

// heap prints the free heap after a collection, so what's left over is
// what the benchmark still holds or leaked, not garbage waiting for the
// collector.
func heap(after string) {
	runtime.GC()
	var m runtime.MemStats
	runtime.ReadMemStats(&m)
	s("@heap " + after + " ")
	n(int64(m.HeapSys - m.HeapInuse))
	end()
}

// ---- compute workloads ----

func lcg(s uint32) uint32 { return s*1103515245 + 12345 }

func crcFill(buf []byte) {
	s := uint32(1)
	for i := range buf {
		s = lcg(s)
		buf[i] = byte(s >> 16)
	}
}

func crc32(buf []byte) uint32 {
	c := ^uint32(0)
	for _, b := range buf {
		c ^= uint32(b)
		for k := 0; k < 8; k++ {
			if c&1 != 0 {
				c = c>>1 ^ 0xEDB88320
			} else {
				c >>= 1
			}
		}
	}
	return ^c
}

func sortFill(a []int32) {
	s := uint32(2)
	for i := range a {
		s = lcg(s)
		a[i] = int32(s >> 1)
	}
}

func siftDown(a []int32, root, end int) {
	for {
		child := 2*root + 1
		if child > end {
			return
		}
		sw := root
		if a[sw] < a[child] {
			sw = child
		}
		if child+1 <= end && a[sw] < a[child+1] {
			sw = child + 1
		}
		if sw == root {
			return
		}
		a[root], a[sw] = a[sw], a[root]
		root = sw
	}
}

func heapsort(a []int32) {
	n := len(a)
	for start := (n - 2) / 2; start >= 0; start-- {
		siftDown(a, start, n-1)
	}
	for end := n - 1; end > 0; {
		a[end], a[0] = a[0], a[end]
		end--
		siftDown(a, 0, end)
	}
}

func sortCheck(a []int32) uint32 {
	h := uint32(0)
	for i, x := range a {
		if i > 0 && a[i-1] > x {
			return 0
		}
		h = h*31 + uint32(x)
	}
	return h
}

func mandelRow64(py, w, h, maxit int) int {
	total := 0
	cy := -1.0 + 2.0*float64(py)/float64(h)
	for px := 0; px < w; px++ {
		cx := -2.0 + 3.0*float64(px)/float64(w)
		x, y := 0.0, 0.0
		i := 0
		for i < maxit && x*x+y*y <= 4.0 {
			x, y = x*x-y*y+cx, 2.0*x*y+cy
			i++
		}
		total += i
	}
	return total
}

func mandel64(w, h, maxit int) int {
	total := 0
	for py := 0; py < h; py++ {
		total += mandelRow64(py, w, h, maxit)
	}
	return total
}

func mandel32(w, h, maxit int) int {
	total := 0
	for py := 0; py < h; py++ {
		cy := float32(-1.0) + 2.0*float32(py)/float32(h)
		for px := 0; px < w; px++ {
			cx := float32(-2.0) + 3.0*float32(px)/float32(w)
			var x, y float32
			i := 0
			for i < maxit && x*x+y*y <= 4.0 {
				x, y = x*x-y*y+cx, 2.0*x*y+cy
				i++
			}
			total += i
		}
	}
	return total
}

func matFill(ma, mb []float32) {
	for i := 0; i < matN; i++ {
		for j := 0; j < matN; j++ {
			ma[i*matN+j] = float32((i*j)%7-3) * 0.25
			mb[i*matN+j] = float32((i+j)%5-2) * 0.5
		}
	}
}

func matmul(ma, mb, mc []float32) {
	for i := 0; i < matN; i++ {
		for j := 0; j < matN; j++ {
			var s float32
			for k := 0; k < matN; k++ {
				s += ma[i*matN+k] * mb[k*matN+j]
			}
			mc[i*matN+j] = s
		}
	}
}

func matCheck(mc []float32) int64 {
	s := 0.0
	for _, x := range mc {
		s += float64(x)
	}
	return int64(s * 4)
}

// timed runs work warmup+reps times, timing only work: prep runs before
// each run and result after it, as in bench.c's TIMED. It reports the
// samples and the last result.
func timed(name string, prep, work func(), result func() int64) {
	var t [reps]int64
	var c int64
	for r := 0; r < warmup+reps; r++ {
		prep()
		t0 := nowUS()
		work()
		dt := nowUS() - t0
		if r >= warmup {
			t[r-warmup] = dt
		}
		c = result()
	}
	emit(name, "us", t[:])
	check(name, c)
}

func nothing() {}

var (
	buf        [crcBytes]byte
	sortA      [sortN]int32
	ma, mb, mc [matN * matN]float32
)

func compute() {
	var t [reps]int64
	for r := 0; r < warmup+reps; r++ {
		t0 := nowUS()
		var last int64
		for k := 0; k < clockReads; k++ {
			last = nowUS()
		}
		if r >= warmup {
			t[r-warmup] = last - t0
		}
	}
	emit("clock_1000", "us", t[:])
	check("clock_1000", clockReads)

	crcFill(buf[:])
	var c uint32
	timed("crc32", nothing, func() { c = crc32(buf[:]) }, func() int64 { return int64(c) })
	timed("heapsort", func() { sortFill(sortA[:]) }, func() { heapsort(sortA[:]) },
		func() int64 { return int64(sortCheck(sortA[:])) })
	var total int
	timed("mandel_f64", nothing,
		func() { total = mandel64(opaque(&mandelW), opaque(&mandelH), opaque(&mandelIt)) },
		func() int64 { return int64(total) })
	timed("mandel_f32", nothing,
		func() { total = mandel32(opaque(&mandelW), opaque(&mandelH), opaque(&mandelIt)) },
		func() int64 { return int64(total) })
	matFill(ma[:], mb[:])
	timed("matmul_f32", nothing, func() { matmul(ma[:], mb[:], mc[:]) },
		func() int64 { return matCheck(mc[:]) })
}

// ---- tasks and channels ----

type msg struct{ seq, v int }

var (
	ready = make(chan int64, 4)
	start = make(chan int, 1)
	msgs  = make(chan msg, queueMsgs)
	ping  = make(chan int, 4)
	pong  = make(chan int, 4)
	part  = make(chan int, 4)
	stop  = make(chan struct{}, 1)
	spun  = make(chan int, 1)

	// ticks carries each timer tick's time, sent by the board's interrupt.
	ticks = make(chan int64, 16)

	samples [timerTicks + 16]int64
	gaps    [timerTicks]int64
	wake    [timerTicks]int64
)

func producer(wg *sync.WaitGroup) {
	defer wg.Done()
	ready <- coreID()
	k := <-start
	for i := 0; i < k; i++ {
		msgs <- msg{seq: i, v: i * 3}
	}
}

func queueTput() {
	var t [reps]int64
	var wg sync.WaitGroup
	sum := 0
	var workerCore int64
	for r := 0; r < warmup+reps; r++ {
		wg.Add(1)
		go producer(&wg)
		workerCore = <-ready
		t0 := nowUS()
		start <- queueMsgs
		sum = 0
		for k := 0; k < queueMsgs; k++ {
			m := <-msgs
			_ = m.seq
			sum += m.v
		}
		dt := nowUS() - t0
		wg.Wait()
		if r >= warmup {
			t[r-warmup] = dt
		}
	}
	s("@meta queue_worker_core ")
	n(workerCore)
	s(" main_core ")
	n(coreID())
	end()
	emit("queue_2000", "us", t[:])
	check("queue_2000", int64(sum))
}

func ponger(wg *sync.WaitGroup) {
	defer wg.Done()
	ready <- coreID()
	for p := range ping {
		if p < 0 {
			return
		}
		pong <- p
	}
}

func pingpong() {
	var wg sync.WaitGroup
	k := 0
	wg.Add(1)
	go ponger(&wg)
	<-ready
	for r := 0; r < warmup*10+pingRounds*5; r++ {
		t0 := nowUS()
		ping <- r
		p := <-pong
		dt := nowUS() - t0
		if r >= warmup*10 && p == r {
			samples[k] = dt
			k++
		}
	}
	ping <- -1
	wg.Wait()
	emit("pingpong", "us", samples[:k])
	check("pingpong", int64(k))
}

func noop(wg *sync.WaitGroup) { wg.Done() }

func spawnWait() {
	var wg sync.WaitGroup
	k := 0
	for r := 0; r < warmup+spawnN; r++ {
		t0 := nowUS()
		wg.Add(1)
		go noop(&wg)
		wg.Wait()
		dt := nowUS() - t0
		if r >= warmup {
			samples[k] = dt
			k++
		}
	}
	emit("spawn_wait", "us", samples[:k])
	check("spawn_wait", int64(k))
}

func mandelPart(j, k int, wg *sync.WaitGroup) {
	defer wg.Done()
	w, h, it := opaque(&scaleW), opaque(&scaleH), opaque(&scaleIt)
	total := 0
	for py := j; py < h; py += k {
		total += mandelRow64(py, w, h, it)
	}
	part <- total
}

func scaling() {
	for _, c := range []struct {
		k    int
		name string
	}{{1, "scale_1w"}, {2, "scale_2w"}, {4, "scale_4w"}} {
		var t [reps]int64
		var wg sync.WaitGroup
		total := 0
		for r := 0; r < warmup+reps; r++ {
			t0 := nowUS()
			wg.Add(c.k)
			for j := 0; j < c.k; j++ {
				go mandelPart(j, c.k, &wg)
			}
			total = 0
			for j := 0; j < c.k; j++ {
				total += <-part
			}
			wg.Wait()
			dt := nowUS() - t0
			if r >= warmup {
				t[r-warmup] = dt
			}
		}
		emit(c.name, "us", t[:])
		check(c.name, int64(total))
	}
	var serial int
	timed("scale_main", nothing,
		func() { serial = mandel64(opaque(&scaleW), opaque(&scaleH), opaque(&scaleIt)) },
		func() int64 { return int64(serial) })
}

// spinner keeps a core busy. Every 4096 iterations it checks whether to
// stop and yields, as the C worker checks its queue: with TinyGo's
// default scheduler a goroutine runs until it blocks or yields.
func spinner(wg *sync.WaitGroup) {
	defer wg.Done()
	k := 0
	for {
		k++
		if k%4096 == 0 {
			select {
			case <-stop:
				spun <- k
				return
			default:
			}
			runtime.Gosched()
		}
	}
}

func timerRun(names [3]string) {
	ng, nw := 0, 0
	var missed int64
	last := int64(-1)
	timeout := time.NewTimer(time.Hour)
	timeout.Stop()
	timerStart(timerUS)
	for i := 0; i < timerTicks+10; i++ {
		timeout.Reset(100 * time.Millisecond)
		var at int64
		select {
		case at = <-ticks:
		case <-timeout.C:
			missed++
			continue
		}
		now := nowUS()
		if !timeout.Stop() {
			select {
			case <-timeout.C:
			default:
			}
		}
		if i >= 10 {
			wake[nw] = now - at
			nw++
			if last >= 0 {
				gaps[ng] = at - last
				ng++
			}
		}
		last = at
	}
	timerStop()
	for len(ticks) > 0 {
		<-ticks
	}
	emit(names[1], "us", gaps[:ng])
	emit(names[2], "us", wake[:nw])
	check(names[0], missed)
}

func timers() {
	timerRun([3]string{"timer_idle", "timer_idle_gap", "timer_idle_wake"})
	heap("timer_idle")
	var wg sync.WaitGroup
	wg.Add(1)
	go spinner(&wg)
	timerRun([3]string{"timer_busy", "timer_busy_gap", "timer_busy_wake"})
	stop <- struct{}{}
	<-spun
	wg.Wait()
	heap("timer_busy")
}

func main() {
	epoch = time.Now()
	boardInit()
	s("@meta impl tinygo")
	end()
	s("@meta scheduler " + scheduler)
	end()
	meta("cpu_mhz", cpuMHz())
	meta("main_core", coreID())
	meta("hardware_threads", int64(runtime.NumCPU()))
	heap("start")
	compute()
	queueTput()
	heap("queue_2000")
	pingpong()
	heap("pingpong")
	spawnWait()
	heap("spawn_wait")
	scaling()
	timers()
	s("@done")
	end()
	for {
		time.Sleep(time.Hour)
	}
}
