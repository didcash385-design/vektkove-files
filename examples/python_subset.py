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
