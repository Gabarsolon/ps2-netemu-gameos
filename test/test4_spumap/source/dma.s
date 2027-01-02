# One transfer, then stop. 0x100: address, 0x110: size, 0x120: command. The buffer is at 0x400.
	.text
	.global _start
_start:
	lqa	$2, 0x100
	lqa	$3, 0x110
	lqa	$4, 0x120
	ila	$5, 0x400
	il	$6, 0
	wrch	$ch16, $5
	wrch	$ch17, $6
	wrch	$ch18, $2
	wrch	$ch19, $3
	wrch	$ch20, $6
	wrch	$ch21, $4
	il	$7, 1
	wrch	$ch22, $7
	il	$8, 2
	wrch	$ch23, $8
	rdch	$9, $ch24
	stop	0x42
