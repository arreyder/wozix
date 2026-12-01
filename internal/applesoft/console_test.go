package applesoft

import (
	"bytes"
	"fmt"
	"strings"
	"testing"
)

type transcript struct {
	in     bytes.Buffer
	steps  []exchange
	failed error
}

type exchange struct {
	line, reply string
}

func (r *transcript) Write(data []byte) (int, error) {
	if len(r.steps) == 0 || string(data) != r.steps[0].line+"\r" {
		r.failed = fmt.Errorf("unexpected command %q, remaining exchanges %+v", data, r.steps)
		return 0, r.failed
	}
	for _, b := range []byte(r.steps[0].reply) {
		r.in.WriteByte(b | 0x80)
	}
	r.steps = r.steps[1:]
	return len(data), nil
}

func (r *transcript) Read(p []byte) (int, error) { return r.in.Read(p) }

func TestUploadVerifiesBeforeCall(t *testing.T) {
	const write = "POKE 24576,169:POKE 24577,0:POKE 24578,255"
	const read = `FOR I=24576 TO 24578:PRINT PEEK(I);",";:NEXT:PRINT`
	const call = "CALL 24576"
	for _, correct := range []bool{true, false} {
		t.Run(fmt.Sprint(correct), func(t *testing.T) {
			answer := "169,0,255,"
			if !correct {
				answer = "169,1,255,"
			}
			r := &transcript{steps: []exchange{
				{write, "\r\n]" + write + "\r\n\r\n]"},
				{read, read + "\r\n" + answer + "\r\n\r\n]"},
			}}
			if correct {
				r.steps = append(r.steps, exchange{call, call + "\r\n"})
			}
			c := New(r, 0)
			err := c.Upload(0x6000, []byte{0xa9, 0, 0xff})
			if correct {
				if err != nil {
					t.Fatal(err)
				}
				if err := c.Enter(0x6000); err != nil {
					t.Fatal(err)
				}
			} else if err == nil || !strings.Contains(err.Error(), "verify $6001") {
				t.Fatalf("unexpected verification result: %v", err)
			}
			if r.failed != nil || len(r.steps) != 0 {
				t.Fatalf("remaining exchanges %v, error %v", r.steps, r.failed)
			}
		})
	}
}

func TestCommandRejectsDroppedCharactersAndErrors(t *testing.T) {
	for _, reply := range []string{
		"PRINT 22\r\n22\r\n\r\n]",
		"PRINT 2+2\r\n?SYNTAX ERROR\r\n\r\n]",
	} {
		r := &transcript{steps: []exchange{{"PRINT 2+2", reply}}}
		if _, err := New(r, 0).Line("PRINT 2+2"); err == nil {
			t.Fatalf("accepted %q", reply)
		}
	}
}
