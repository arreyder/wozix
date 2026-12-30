package a2lsm

import (
	"encoding/hex"
	"encoding/json"
	"fmt"
	"io"
	"strings"
)

func textBytes(s string) []byte {
	b := []byte(s)
	if b == nil {
		return []byte{}
	}
	return b
}

func writeJSONLine(w io.Writer, value any) error {
	data, err := json.Marshal(value)
	if err != nil {
		return err
	}
	data = append(data, '\n')
	_, err = w.Write(data)
	return err
}

func usageText() string {
	return "usage: a2lsm-oracle [--dir DIR] [--json] {put KEY VALUE|get KEY|del KEY|scan [START [END]]|stats}\n"
}

func cliUsageError(stderr io.Writer, msg string) int {
	fmt.Fprint(stderr, usageText())
	fmt.Fprintf(stderr, "a2lsm-oracle: error: %s\n", msg)
	return 2
}

func cliError(stderr io.Writer, asJSON bool, err error) int {
	if asJSON {
		_ = writeJSONLine(stderr, map[string]string{"error": err.Error()})
	} else {
		fmt.Fprintf(stderr, "a2lsm: %s\n", err.Error())
	}
	return 2
}

func cliNotFound(stderr io.Writer, asJSON bool) int {
	if asJSON {
		_ = writeJSONLine(stderr, map[string]string{"error": "key not found"})
	} else {
		fmt.Fprintln(stderr, "a2lsm: key not found")
	}
	return 1
}

// RunCLI executes the a2lsm-oracle command line (mirroring tools/a2lsm.py's
// put/get/del/scan/stats interface) and returns the process exit code.
func RunCLI(args []string, stdout, stderr io.Writer) int {
	dir := ""
	asJSON := false
	index := 0
	for index < len(args) {
		arg := args[index]
		switch {
		case arg == "--json":
			asJSON = true
			index++
		case arg == "--dir":
			if index+1 >= len(args) {
				return cliUsageError(stderr, "argument --dir: expected one argument")
			}
			dir = args[index+1]
			index += 2
		case strings.HasPrefix(arg, "--dir="):
			dir = strings.TrimPrefix(arg, "--dir=")
			index++
		case arg == "--help" || arg == "-h":
			fmt.Fprint(stdout, usageText())
			return 0
		case strings.HasPrefix(arg, "-"):
			return cliUsageError(stderr, "unrecognized arguments: "+arg)
		default:
			goto command
		}
	}
command:
	if dir == "" {
		return cliUsageError(stderr, "the following arguments are required: --dir")
	}
	if index >= len(args) {
		return cliUsageError(stderr, "the following arguments are required: command")
	}
	command := args[index]
	rest := args[index+1:]
	switch command {
	case "put":
		if len(rest) != 2 {
			return cliUsageError(stderr, "put requires KEY VALUE")
		}
	case "get", "del":
		if len(rest) != 1 {
			return cliUsageError(stderr, command+" requires KEY")
		}
	case "scan":
		if len(rest) > 2 {
			return cliUsageError(stderr, "scan accepts at most START END")
		}
	case "stats":
		if len(rest) != 0 {
			return cliUsageError(stderr, "stats accepts no arguments")
		}
	default:
		return cliUsageError(stderr, "invalid choice: "+command)
	}

	store, err := OpenStore(dir)
	if err != nil {
		return cliError(stderr, asJSON, err)
	}
	switch command {
	case "put":
		key := textBytes(rest[0])
		value := textBytes(rest[1])
		if err := store.Put(key, value); err != nil {
			return cliError(stderr, asJSON, err)
		}
		if asJSON {
			if err := writeJSONLine(stdout, map[string]string{"command": "put", "status": "ok"}); err != nil {
				return cliError(stderr, asJSON, err)
			}
		}
		return 0
	case "del":
		key := textBytes(rest[0])
		if err := store.Delete(key); err != nil {
			return cliError(stderr, asJSON, err)
		}
		if asJSON {
			if err := writeJSONLine(stdout, map[string]string{"command": "del", "status": "ok"}); err != nil {
				return cliError(stderr, asJSON, err)
			}
		}
		return 0
	case "get":
		key := textBytes(rest[0])
		value, ok, err := store.Get(key)
		if err != nil {
			return cliError(stderr, asJSON, err)
		}
		if !ok {
			return cliNotFound(stderr, asJSON)
		}
		if asJSON {
			if err := writeJSONLine(stdout, map[string]string{
				"key_hex":   hex.EncodeToString(key),
				"value_hex": hex.EncodeToString(value),
			}); err != nil {
				return cliError(stderr, asJSON, err)
			}
		} else if _, err := stdout.Write(value); err != nil {
			return cliError(stderr, asJSON, err)
		}
		return 0
	case "scan":
		var start, end []byte
		if len(rest) >= 1 {
			start = textBytes(rest[0])
		}
		if len(rest) == 2 {
			end = textBytes(rest[1])
		}
		rows, err := store.Scan(start, end)
		if err != nil {
			return cliError(stderr, asJSON, err)
		}
		if asJSON {
			entries := make([][]string, 0, len(rows))
			for _, row := range rows {
				entries = append(entries, []string{
					hex.EncodeToString(row.Key),
					hex.EncodeToString(row.Value),
				})
			}
			if err := writeJSONLine(stdout, map[string]any{"entries": entries}); err != nil {
				return cliError(stderr, asJSON, err)
			}
		} else {
			for _, row := range rows {
				if _, err := fmt.Fprintf(stdout, "%s\t%s\n",
					hex.EncodeToString(row.Key), hex.EncodeToString(row.Value)); err != nil {
					return cliError(stderr, asJSON, err)
				}
			}
		}
		return 0
	case "stats":
		stats, err := store.Stats()
		if err != nil {
			return cliError(stderr, asJSON, err)
		}
		if err := writeJSONLine(stdout, stats); err != nil {
			return cliError(stderr, asJSON, err)
		}
		return 0
	}
	return 2
}
