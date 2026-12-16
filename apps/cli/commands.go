package cli

import (
	"bufio"
	"context"
	"errors"
	"fmt"
	"os"
)

func Run(ctx context.Context, args []string) error {
	if len(args) == 0 {
		return errors.New("usage: woscap pair|discover|TV_IP")
	}
	switch args[0] {
	case "pair":
		if len(args) != 2 {
			return errors.New("usage: pair TV_IP")
		}
		fmt.Fprint(os.Stderr, "Words shown on the TV: ")
		phrase, err := bufio.NewReader(os.Stdin).ReadString('\n')
		if err != nil && phrase == "" {
			return err
		}
		if err := PairTV(ctx, args[1], phrase); err != nil {
			return err
		}
		fmt.Println("Paired.")
		return nil
	case "browser":
		if len(args) < 2 {
			return errors.New("usage: woscap browser TV_IP [--port PORT]")
		}
		return runBrowserBridge(ctx, args[1], args[2:])
	case "player":
		return runPlayerPage(ctx, args[1:])
	case "pointer-stream":
		if len(args) != 2 {
			return errors.New("usage: woscap pointer-stream TV_IP")
		}
		return runPointerStream(ctx, args[1])
	case "known":
		if len(args) != 1 {
			return errors.New("list saved pairings using the PC CLI")
		}
		addresses, err := knownTVs()
		for _, address := range addresses {
			fmt.Println(address)
		}
		return err
	case "discover":
		found, err := browse(ctx)
		if err != nil {
			return err
		}
		for _, tv := range found {
			if len(args) == 2 && args[1] == "--named" {
				fmt.Printf("%s\t%s\n", tv.Address, discoveryDisplayName(tv.Name))
			} else {
				fmt.Println(tv.Address)
			}
		}
		return nil
	default:
		if len(args) < 2 {
			return errors.New("specify a TV operation")
		}
		return RequestTV(ctx, args[0], args[1:])
	}
}
