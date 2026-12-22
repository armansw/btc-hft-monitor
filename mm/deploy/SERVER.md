# Rent a server and record, step by step

For anyone who wants their own data. No exchange account, no keys, no trading. About an hour of work, then a week of waiting.
Personal research is free under the [license](../../LICENSE.md). Trading real money for profit needs the owner's written permission.

## 1. Choose the place

| Exchange | Where it is reported to run | How sure |
|---|---|---|
| Binance | AWS Tokyo, `ap-northeast-1` | [several](https://latency.glassnode.com/cex/about) [sources](https://cloud.zenlayer.com/blog/crypto-trading-latency-tokyo) |
| Hyperliquid | AWS Tokyo, `ap-northeast-1` | [validators in Tokyo](https://en.cryptonomist.ch/2026/03/30/hyperliquid-latency-tokyo-edge) |
| Bybit | Singapore | [answers fastest from there](https://docs.ccxt.com/blog/how-far-is-your-exchange), not confirmed |

Start with **AWS Tokyo**: close to two of the three. Record where you would later trade, because the delays are part of the data.

**The rules apply to you as well as to the server.** Exchanges refuse some countries. Step 3 shows whether they accept the server. Whether they accept
you is in their terms, and a server elsewhere does not change that.

## 2. Rent it

In the AWS console, switch the region to **Asia Pacific (Tokyo)**, open EC2 and choose *Launch instance*:

| Setting | Value |
|---|---|
| Image | Ubuntu Server 24.04 LTS, 64-bit x86 |
| Type | `c7i.large` (2 CPUs, 4 GB memory) |
| Key pair | create one and keep the downloaded file |
| Network | allow SSH from *My IP* only. Nothing else needs to be open |
| Storage | 150 GB gp3 |

`c7i.large` costs [about $0.11 an hour](https://www.doit.com/compute/spot/ap-northeast-1/c7i.large) (December 2026, not from AWS itself). Eight days are about
$22, plus disk and a public address. Check the total in the [AWS calculator](https://calculator.aws) and set a budget alert. **It costs money until you
terminate it.** Any other provider with Ubuntu 24.04 works the same way.

Log in, with the address shown in the console:
```bash
ssh -i KEYFILE.pem ubuntu@SERVER_ADDRESS
```

## 3. Check that the exchanges accept this server

Do this before anything else. Every line must end in `200`:
```bash
for u in https://fapi.binance.com/fapi/v1/time https://api.bybit.com/v5/market/time; do curl -s -o /dev/null -w "$u %{http_code}\n" $u; done
```
```bash
curl -s -o /dev/null -w "hyperliquid %{http_code}\n" -H "Content-Type: application/json" -d '{"type":"meta"}' https://api.hyperliquid.xyz/info
```
`403` or `451` means refused: terminate the server and either choose another region or leave that exchange out in step 5.

## 4. Install

```bash
git clone https://github.com/armansw/crypto-market-maker && cd crypto-market-maker
```
```bash
sudo mm/deploy/install.sh mm/binance.json
```
This builds the program, creates a user without login and sets the clock. It takes a few minutes and starts nothing. Then check the clock.
It should be off by less than a millisecond:
```bash
chronyc tracking | grep "System time"
```

## 5. Start recording

Only if an exchange refused you in step 3, or to change the number of coins:
```bash
echo 'RECORD_ARGS=--venues binance,hyperliquid --coins 60' | sudo tee /etc/mm/record.env
```
Start it. It survives crashes and reboots:
```bash
sudo systemctl enable --now mm-record
```
After a minute, every exchange should show `up` equal to `connections`, `events` growing and `silent_s` near zero:
```bash
cat /var/lib/mm/data/status.json
```
If the file is missing, the reason is here:
```bash
journalctl -u mm-record -n 30
```

## 6. Once a day

```bash
/opt/mm/mm inspect /var/lib/mm/data/*.zst
```
Finished files should say `OK`. A few coins with problems are normal, a whole exchange is not. The first and last file are shorter days.
```bash
df -h /var/lib/mm
```
Plan for 6 GB a day or more. Recording stops when less than 5 GB are free.

## 7. After at least 7 full days

On your own computer, copy the finished files (AWS charges for outgoing traffic beyond a free monthly amount):
```bash
scp -i KEYFILE.pem "ubuntu@SERVER_ADDRESS:/var/lib/mm/data/*.zst" .
```
Check the copies with `mm inspect`. Then **terminate** the instance in the EC2 console. *Stop* is not enough: the disk keeps costing money, and
terminating deletes it, so copy first.

What to do with the files: [joining and testing](../README.md#recording-three-exchanges-at-once). Fit on the first two days, judge on the rest, and
look at the judging days once. Expect a "no": [everything tried so far](../FINDINGS.md) failed after fees.
