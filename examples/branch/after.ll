define i32 @select_value(i1 %cond) {
entry:
 br i1 %cond, label %right, label %left
left:
 br label %merge
right:
 br label %merge
merge:
 %result = phi i32 [1, %left], [3, %right]
 ret i32 %result
}
