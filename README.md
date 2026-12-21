# Description

A lightweight, context-tagged logging library built on top of **psi-comm** and **psi-shared**.

Each log source identifies itself with a short context label (default `"LOGG"`, overridden by `#define LOG_CTX "MY_CTX"` before including the header). Multiple independent logger contexts can coexist in the same process — each gets its own `LoggerSingleton` instance.

Messages are transported via an IPC client/server pair (`LoggerClient` / `LoggerServer`) using shared memory. If no logger server is attached, messages are still emitted locally. A server can be a separate process that aggregates and displays logs from multiple clients.

**Log levels** (low → high): `TRACE`, `DEBUG`, `INFO`, `WARNING`, `ERROR`

**Message format** (comma-separated fields):
```
timestampId, local_time, logLevel, processId, threadName, address, fileName, fnName, line, msg
```

### Macros

**Instance methods** (capture `this` address):
```cpp
LOG_TRACE(x)   LOG_DEBUG(x)   LOG_INFO(x)   LOG_WARN(x)   LOG_ERROR(x)
```

**Static / free-function context** (address reported as 0):
```cpp
LOG_TRACE_STATIC(x)   LOG_DEBUG_STATIC(x)   LOG_INFO_STATIC(x)
LOG_WARN_STATIC(x)    LOG_ERROR_STATIC(x)
```

The `x` argument is streamed into a `std::ostringstream`, so any `operator<<`-capable value is accepted.

### Logger server

`psi-logger-server` gathers the records of every program on the machine that logs with psi-logger and writes them into one file:
```
psi-logger-server [--file <path>]
```
The records are added to the file (`psi.log` in the current directory by default), one line each, the name of the program first:
```
PSI_EXAMPLES,1,2026-12-21T09:32:00.592Z,TRACE,14212,0001, static,EntryPoint.cpp:22,main,test,
```
The records of one program stay in the order in which it wrote them. A program that starts before the server keeps its last 1000 records and sends them when the server appears; a program that ends waits a moment for the server to take what it has sent. Short records travel several in one call, a long one in pieces that the server puts together again. If records of a program did not reach the server (it logged more than the server took for too long), the file has a line of the level `LOST` in their place. Run one server per machine. The same server is available to a program of its own as the class `psi::logger::LogServer` (`psi/logger/LogServer.h`).

By default a program prints its records to stdout as well. `getLoggerInstance(name).setConsoleOutput(...)` changes that: `ConsoleOutput::WITHOUT_SERVER` prints only while the program is not registered with a server, `ConsoleOutput::NEVER` prints nothing.

### IPC configurations

The logger is a client of a `psi-shared` IPC service, so the library is built once for every configuration of `psi-shared` (see `psi/shared/ipc_config.h`). A program links the logger of its configuration:

| Definition | psi-shared | psi-logger | Logger service | Server |
|---|---|---|---|---|
| none | `psi-shared` | `psi-logger` | `LoggerService` | `psi-logger-server` |
| `PSI_IPC_CONFIG_32K` | `psi-shared-32k` | `psi-logger-32k` | `LoggerService-32k` | `psi-logger-server-32k` |
| `PSI_IPC_CONFIG_1M` | `psi-shared-1m` | `psi-logger-1m` | `LoggerService-1m` | `psi-logger-server-1m` |

Programs of different configurations cannot be clients of one service, so each configuration has a logger service and a server of its own. To gather the records of programs of two configurations, run the two servers; give each a file of its own.

### IPC interface

The service is described in `psi/src/psi/logger/Logger.psi`. The headers `ILogger.h`, `LoggerClient.h` and `LoggerServer.h` in `psi/include/psi/logger` are written from it by `psi-ipc-generator` and are kept in the repository, so the generator is not needed to build the logger; they are not edited by hand.

`LoggerServer` has no methods of its own: a server derives from it and writes `registerClient` and `log`.

# Usage examples
* [1 Simple Logger](https://github.com/darkessence87/psi-logger/tree/master/psi/examples/1_Simple_Logger)