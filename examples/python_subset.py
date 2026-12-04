def factorial(n):
    if n < 2:
        return 1
    else:
        return n * factorial(n - 1)

inventory = ["potion", "shield"]
inventory.append("key")
stats = {"health": 100}
stats["health"] = 90

total = 0
count = 0
while count < 3:
    total = total + count
    count = count + 1

print(factorial(5))
print(len(inventory))
print(stats["health"])
print(total)

step_total = 0
for value in range(1, 6, 2):
    step_total += value

if step_total == 0:
    print("zero")
elif step_total == 3:
    print("three")
elif step_total == 9:
    print("step total")
else:
    print("other")

for value in range(3, -1, -1):
    print(value)

score = 10
score -= 2
score *= 3
score /= 4
score %= 4
score **= 3
print(score)

label = "v"
label += "2"
print(label)
